#define _POSIX_C_SOURCE 200809L
#include <vulkan/vulkan.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define COMPUTE_N 64u
#define IMG_W 64u
#define IMG_H 64u
#define FENCE_TIMEOUT_NS (10ull * 1000ull * 1000ull * 1000ull)

#define VK_CHECK(expr)                                                        \
    do {                                                                      \
        VkResult _vk_r = (expr);                                              \
        if (_vk_r != VK_SUCCESS) {                                            \
            fprintf(stderr, "[smoke] FAIL %s:%d: %s -> %s (%d)\n", __FILE__,  \
                    __LINE__, #expr, vk_result_name(_vk_r), (int)_vk_r);      \
            fflush(stderr);                                                   \
            exit(1);                                                          \
        }                                                                     \
    } while (0)

static const char *vk_result_name(VkResult r)
{
    switch (r) {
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
    case VK_ERROR_UNKNOWN: return "VK_ERROR_UNKNOWN";
    case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
    case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
    case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
    case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
    default: return "VK_RESULT_OTHER";
    }
}

static uint32_t find_memory_type(VkPhysicalDevice phys, uint32_t type_bits,
                                 VkMemoryPropertyFlags props)
{
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(phys, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        if ((type_bits & (1u << i)) &&
            (mp.memoryTypes[i].propertyFlags & props) == props) {
            return i;
        }
    }
    fprintf(stderr, "[smoke] FAIL: no memory type for bits=0x%x props=0x%x\n",
            type_bits, (unsigned)props);
    fflush(stderr);
    exit(1);
}

typedef struct {
    VkBuffer buffer;
    VkDeviceMemory memory;
} HostBuffer;

static HostBuffer create_host_buffer(VkPhysicalDevice phys, VkDevice dev,
                                     VkDeviceSize size, VkBufferUsageFlags usage)
{
    HostBuffer hb = { .buffer = VK_NULL_HANDLE, .memory = VK_NULL_HANDLE };
    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VK_CHECK(vkCreateBuffer(dev, &bci, NULL, &hb.buffer));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, hb.buffer, &mr);
    uint32_t idx = find_memory_type(phys, mr.memoryTypeBits,
                                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = mr.size,
        .memoryTypeIndex = idx,
    };
    VK_CHECK(vkAllocateMemory(dev, &mai, NULL, &hb.memory));
    VK_CHECK(vkBindBufferMemory(dev, hb.buffer, hb.memory, 0));
    return hb;
}

static void destroy_host_buffer(VkDevice dev, HostBuffer *hb)
{
    if (hb->buffer != VK_NULL_HANDLE)
        vkDestroyBuffer(dev, hb->buffer, NULL);
    if (hb->memory != VK_NULL_HANDLE)
        vkFreeMemory(dev, hb->memory, NULL);
}

static uint32_t *load_spv(const char *dir, const char *name, size_t *out_size)
{
    char path[4096];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "[smoke] FAIL: cannot open shader %s\n", path);
        fflush(stderr);
        exit(1);
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fprintf(stderr, "[smoke] FAIL: fseek %s\n", path);
        exit(1);
    }
    long len = ftell(f);
    if (len <= 0 || (len % 4) != 0) {
        fprintf(stderr, "[smoke] FAIL: bad shader size %ld for %s\n", len, path);
        fclose(f);
        exit(1);
    }
    rewind(f);
    void *buf = malloc((size_t)len);
    if (!buf || fread(buf, 1, (size_t)len, f) != (size_t)len) {
        fprintf(stderr, "[smoke] FAIL: read %s\n", path);
        fclose(f);
        free(buf);
        exit(1);
    }
    fclose(f);
    *out_size = (size_t)len;
    return (uint32_t *)buf;
}

static VkShaderModule make_shader(VkDevice dev, const char *dir, const char *name)
{
    size_t size = 0;
    uint32_t *code = load_spv(dir, name, &size);
    VkShaderModuleCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = size,
        .pCode = code,
    };
    VkShaderModule mod = VK_NULL_HANDLE;
    VK_CHECK(vkCreateShaderModule(dev, &ci, NULL, &mod));
    free(code);
    return mod;
}

static VkResult submit_and_wait(VkDevice dev, VkQueue queue,
                                VkCommandBuffer cmd, VkFence fence,
                                const char *stage)
{
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    fprintf(stderr, "[smoke] %s: vkQueueSubmit...\n", stage);
    fflush(stderr);
    VkResult r = vkResetFences(dev, 1, &fence);
    if (r != VK_SUCCESS)
        return r;
    r = vkQueueSubmit(queue, 1, &si, fence);
    if (r != VK_SUCCESS)
        return r;
    fprintf(stderr, "[smoke] %s: submitted, waiting fence up to 10s...\n", stage);
    fflush(stderr);
    return vkWaitForFences(dev, 1, &fence, VK_TRUE, FENCE_TIMEOUT_NS);
}

static int compute_test(VkPhysicalDevice phys, VkDevice dev, VkQueue queue,
                        VkCommandPool pool, VkFence fence, const char *dir)
{
    printf("[smoke] == stage: compute ==\n");
    fflush(stdout);
    const VkDeviceSize bytes = COMPUTE_N * sizeof(uint32_t);
    HostBuffer hb = create_host_buffer(phys, dev, bytes,
                                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    void *mapped = NULL;
    VK_CHECK(vkMapMemory(dev, hb.memory, 0, bytes, 0, &mapped));
    memset(mapped, 0, bytes);

    VkShaderModule shader = make_shader(dev, dir, "vk_v9_smoke_compute.spv");
    VkDescriptorSetLayoutBinding binding = {
        .binding = 0,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = 1,
        .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
    };
    VkDescriptorSetLayoutCreateInfo dslci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &binding,
    };
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VK_CHECK(vkCreateDescriptorSetLayout(dev, &dslci, NULL, &dsl));

    VkPipelineLayoutCreateInfo plci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &dsl,
    };
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VK_CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &layout));

    VkPipelineShaderStageCreateInfo stage = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_COMPUTE_BIT,
        .module = shader,
        .pName = "main",
    };
    VkComputePipelineCreateInfo cpci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = stage,
        .layout = layout,
    };
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkResult r = vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci, NULL, &pipeline);
    if (r != VK_SUCCESS) {
        fprintf(stderr, "[smoke] compute: vkCreateComputePipelines -> %s (%d)\n",
                vk_result_name(r), (int)r);
        fflush(stderr);
        return 1;
    }

    VkDescriptorPoolSize pool_size = {
        .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = 1,
    };
    VkDescriptorPoolCreateInfo dpci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1,
        .poolSizeCount = 1,
        .pPoolSizes = &pool_size,
    };
    VkDescriptorPool dp = VK_NULL_HANDLE;
    VK_CHECK(vkCreateDescriptorPool(dev, &dpci, NULL, &dp));
    VkDescriptorSetAllocateInfo dsai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = dp,
        .descriptorSetCount = 1,
        .pSetLayouts = &dsl,
    };
    VkDescriptorSet set = VK_NULL_HANDLE;
    VK_CHECK(vkAllocateDescriptorSets(dev, &dsai, &set));
    VkDescriptorBufferInfo dbi = {
        .buffer = hb.buffer,
        .offset = 0,
        .range = VK_WHOLE_SIZE,
    };
    VkWriteDescriptorSet write = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = set,
        .dstBinding = 0,
        .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .pBufferInfo = &dbi,
    };
    vkUpdateDescriptorSets(dev, 1, &write, 0, NULL);

    VkCommandBufferAllocateInfo cbai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VK_CHECK(vkAllocateCommandBuffers(dev, &cbai, &cmd));
    VkCommandBufferBeginInfo cbbi = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    VK_CHECK(vkBeginCommandBuffer(cmd, &cbbi));
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1,
                            &set, 0, NULL);
    vkCmdDispatch(cmd, 1, 1, 1);
    VkMemoryBarrier mb = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
    };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    VK_CHECK(vkEndCommandBuffer(cmd));

    r = submit_and_wait(dev, queue, cmd, fence, "compute");
    if (r != VK_SUCCESS) {
        fprintf(stderr, "[smoke] compute: submit/wait -> %s (%d)\n",
                vk_result_name(r), (int)r);
        fflush(stderr);
        return 1;
    }
    printf("[smoke] compute: fence signaled\n");

    const uint32_t *v = (const uint32_t *)mapped;
    uint32_t bad = 0;
    for (uint32_t i = 0; i < COMPUTE_N; i++) {
        uint32_t exp = i * 3u + 7u;
        if (v[i] != exp) {
            if (bad < 4)
                printf("[smoke] compute mismatch idx=%u expected=%u actual=%u\n",
                       i, exp, v[i]);
            bad++;
        }
    }
    printf("[smoke] compute: %u/%u values match\n", COMPUTE_N - bad, COMPUTE_N);
    printf(bad == 0 ? "COMPUTE_PASS\n" : "COMPUTE_FAIL\n");
    fflush(stdout);

    vkFreeCommandBuffers(dev, pool, 1, &cmd);
    vkDestroyDescriptorPool(dev, dp, NULL);
    vkDestroyPipeline(dev, pipeline, NULL);
    vkDestroyPipelineLayout(dev, layout, NULL);
    vkDestroyDescriptorSetLayout(dev, dsl, NULL);
    vkDestroyShaderModule(dev, shader, NULL);
    vkUnmapMemory(dev, hb.memory);
    destroy_host_buffer(dev, &hb);
    return bad == 0 ? 0 : 1;
}

static int pixel_test(VkPhysicalDevice phys, VkDevice dev, VkQueue queue,
                      VkCommandPool pool, VkFence fence, const char *dir)
{
    printf("[smoke] == stage: offscreen pixel ==\n");
    fflush(stdout);
    const VkDeviceSize pixel_bytes = (VkDeviceSize)IMG_W * IMG_H * 4u;

    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .extent = { IMG_W, IMG_H, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    VkImage image = VK_NULL_HANDLE;
    VK_CHECK(vkCreateImage(dev, &ici, NULL, &image));
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(dev, image, &mr);
    uint32_t idx = find_memory_type(phys, mr.memoryTypeBits,
                                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = mr.size,
        .memoryTypeIndex = idx,
    };
    VkDeviceMemory image_mem = VK_NULL_HANDLE;
    VK_CHECK(vkAllocateMemory(dev, &mai, NULL, &image_mem));
    VK_CHECK(vkBindImageMemory(dev, image, image_mem, 0));

    VkImageViewCreateInfo ivci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .subresourceRange = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = 1,
        },
    };
    VkImageView view = VK_NULL_HANDLE;
    VK_CHECK(vkCreateImageView(dev, &ivci, NULL, &view));

    VkAttachmentDescription att = {
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
    };
    VkAttachmentReference color_ref = {
        .attachment = 0,
        .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
    };
    VkSubpassDescription subpass = {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1,
        .pColorAttachments = &color_ref,
    };
    VkSubpassDependency dep = {
        .srcSubpass = VK_SUBPASS_EXTERNAL,
        .dstSubpass = 0,
        .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        .srcAccessMask = 0,
        .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
    };
    VkRenderPassCreateInfo rpci = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &att,
        .subpassCount = 1,
        .pSubpasses = &subpass,
        .dependencyCount = 1,
        .pDependencies = &dep,
    };
    VkRenderPass render_pass = VK_NULL_HANDLE;
    VK_CHECK(vkCreateRenderPass(dev, &rpci, NULL, &render_pass));
    VkFramebufferCreateInfo fbci = {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = render_pass,
        .attachmentCount = 1,
        .pAttachments = &view,
        .width = IMG_W,
        .height = IMG_H,
        .layers = 1,
    };
    VkFramebuffer fb = VK_NULL_HANDLE;
    VK_CHECK(vkCreateFramebuffer(dev, &fbci, NULL, &fb));

    VkShaderModule vs = make_shader(dev, dir, "vk_v9_smoke_vertex.spv");
    VkShaderModule fs = make_shader(dev, dir, "vk_v9_smoke_fragment.spv");
    VkPipelineLayoutCreateInfo plci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
    };
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VK_CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &layout));
    VkPipelineShaderStageCreateInfo stages[2] = {
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT,
            .module = vs,
            .pName = "main",
        },
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = fs,
            .pName = "main",
        },
    };
    VkPipelineVertexInputStateCreateInfo vi = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
    };
    VkPipelineInputAssemblyStateCreateInfo ia = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        .primitiveRestartEnable = VK_FALSE,
    };
    VkViewport vp = {
        .x = 0.0f,
        .y = 0.0f,
        .width = (float)IMG_W,
        .height = (float)IMG_H,
        .minDepth = 0.0f,
        .maxDepth = 1.0f,
    };
    VkRect2D scissor = { .offset = { 0, 0 }, .extent = { IMG_W, IMG_H } };
    VkPipelineViewportStateCreateInfo vps = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .pViewports = &vp,
        .scissorCount = 1,
        .pScissors = &scissor,
    };
    VkPipelineRasterizationStateCreateInfo rs = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE,
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
        .lineWidth = 1.0f,
    };
    VkPipelineMultisampleStateCreateInfo ms = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    VkPipelineColorBlendAttachmentState cba = {
        .blendEnable = VK_FALSE,
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                          VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
    };
    VkPipelineColorBlendStateCreateInfo cbs = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &cba,
    };
    VkGraphicsPipelineCreateInfo gpci = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2,
        .pStages = stages,
        .pVertexInputState = &vi,
        .pInputAssemblyState = &ia,
        .pViewportState = &vps,
        .pRasterizationState = &rs,
        .pMultisampleState = &ms,
        .pColorBlendState = &cbs,
        .layout = layout,
        .renderPass = render_pass,
        .subpass = 0,
    };
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkResult r = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpci, NULL, &pipeline);
    if (r != VK_SUCCESS) {
        fprintf(stderr, "[smoke] pixel: vkCreateGraphicsPipelines -> %s (%d)\n",
                vk_result_name(r), (int)r);
        fflush(stderr);
        return 1;
    }

    HostBuffer rb = create_host_buffer(phys, dev, pixel_bytes,
                                       VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    VkCommandBufferAllocateInfo cbai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VK_CHECK(vkAllocateCommandBuffers(dev, &cbai, &cmd));
    VkCommandBufferBeginInfo cbbi = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    VK_CHECK(vkBeginCommandBuffer(cmd, &cbbi));

    VkClearValue clear = { 0 };
    clear.color.float32[0] = 1.0f;
    clear.color.float32[1] = 0.0f;
    clear.color.float32[2] = 0.0f;
    clear.color.float32[3] = 1.0f;
    VkRenderPassBeginInfo rpbi = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = render_pass,
        .framebuffer = fb,
        .renderArea = { .offset = { 0, 0 }, .extent = { IMG_W, IMG_H } },
        .clearValueCount = 1,
        .pClearValues = &clear,
    };
    vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);

    VkMemoryBarrier to_transfer = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
    };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &to_transfer,
                         0, NULL, 0, NULL);
    VkBufferImageCopy region = {
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .mipLevel = 0,
            .baseArrayLayer = 0,
            .layerCount = 1,
        },
        .imageOffset = { 0, 0, 0 },
        .imageExtent = { IMG_W, IMG_H, 1 },
    };
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           rb.buffer, 1, &region);
    VkMemoryBarrier to_host = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
    };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &to_host, 0, NULL, 0, NULL);
    VK_CHECK(vkEndCommandBuffer(cmd));

    r = submit_and_wait(dev, queue, cmd, fence, "pixel");
    if (r != VK_SUCCESS) {
        fprintf(stderr, "[smoke] pixel: submit/wait -> %s (%d)\n",
                vk_result_name(r), (int)r);
        fflush(stderr);
        return 1;
    }
    printf("[smoke] pixel: fence signaled\n");

    void *mapped = NULL;
    VK_CHECK(vkMapMemory(dev, rb.memory, 0, pixel_bytes, 0, &mapped));
    const uint8_t *px = (const uint8_t *)mapped;
    const uint8_t exp[4] = { 64, 128, 191, 255 };
    uint32_t total = IMG_W * IMG_H;
    uint32_t bad = 0;
    for (uint32_t i = 0; i < total; i++) {
        const uint8_t *p = px + (size_t)i * 4u;
        if (memcmp(p, exp, 4) != 0) {
            if (bad < 6)
                printf("[smoke] pixel[%u] got (%u,%u,%u,%u) expected (%u,%u,%u,%u)\n",
                       i, p[0], p[1], p[2], p[3], exp[0], exp[1], exp[2], exp[3]);
            bad++;
        }
    }
    printf("[smoke] pixel: %u/%u pixels match\n", total - bad, total);
    printf(bad == 0 ? "PIXEL_PASS\n" : "PIXEL_FAIL\n");
    fflush(stdout);

    vkUnmapMemory(dev, rb.memory);
    vkFreeCommandBuffers(dev, pool, 1, &cmd);
    destroy_host_buffer(dev, &rb);
    vkDestroyPipeline(dev, pipeline, NULL);
    vkDestroyPipelineLayout(dev, layout, NULL);
    vkDestroyShaderModule(dev, fs, NULL);
    vkDestroyShaderModule(dev, vs, NULL);
    vkDestroyFramebuffer(dev, fb, NULL);
    vkDestroyRenderPass(dev, render_pass, NULL);
    vkDestroyImageView(dev, view, NULL);
    vkDestroyImage(dev, image, NULL);
    vkFreeMemory(dev, image_mem, NULL);
    return bad == 0 ? 0 : 1;
}

int main(int argc, char **argv)
{
    char dir[4096];
    if (argc > 1) {
        snprintf(dir, sizeof(dir), "%s", argv[1]);
    } else {
        ssize_t n = readlink("/proc/self/exe", dir, sizeof(dir) - 1);
        if (n <= 0) {
            fprintf(stderr, "[smoke] FAIL: readlink /proc/self/exe\n");
            return 1;
        }
        dir[n] = '\0';
        char *slash = strrchr(dir, '/');
        if (slash)
            *slash = '\0';
        else
            snprintf(dir, sizeof(dir), ".");
    }
    fprintf(stderr, "[smoke] shader dir: %s\n", dir);

    VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "vk_v9_smoke",
        .applicationVersion = 1,
        .pEngineName = "atom-panvk-v9",
        .engineVersion = 1,
        .apiVersion = VK_API_VERSION_1_1,
    };
    VkInstanceCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app,
    };
    VkInstance instance = VK_NULL_HANDLE;
    VK_CHECK(vkCreateInstance(&ici, NULL, &instance));

    uint32_t dev_count = 0;
    VkResult r = vkEnumeratePhysicalDevices(instance, &dev_count, NULL);
    if (r != VK_SUCCESS || dev_count == 0) {
        fprintf(stderr, "[smoke] FAIL: vkEnumeratePhysicalDevices -> %s (%d), count=%u\n",
                vk_result_name(r), (int)r, dev_count);
        return 1;
    }
    VkPhysicalDevice *devs = calloc(dev_count, sizeof(*devs));
    if (!devs) {
        fprintf(stderr, "[smoke] FAIL: calloc devices\n");
        return 1;
    }
    VK_CHECK(vkEnumeratePhysicalDevices(instance, &dev_count, devs));
    VkPhysicalDevice phys = devs[0];
    free(devs);

    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(phys, &props);
    printf("[smoke] physical device count: %u\n", dev_count);
    printf("[smoke] device: %s (type=%u, api=%u.%u.%u, driver=0x%x)\n",
           props.deviceName, (unsigned)props.deviceType,
           VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion),
           VK_VERSION_PATCH(props.apiVersion), props.driverVersion);
    fflush(stdout);

    uint32_t qf_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &qf_count, NULL);
    VkQueueFamilyProperties *qfs = calloc(qf_count, sizeof(*qfs));
    if (!qfs) {
        fprintf(stderr, "[smoke] FAIL: calloc queue families\n");
        return 1;
    }
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &qf_count, qfs);
    uint32_t qf = UINT32_MAX;
    for (uint32_t i = 0; i < qf_count; i++) {
        if (qfs[i].queueCount > 0 && (qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
            qf = i;
            break;
        }
    }
    if (qf == UINT32_MAX) {
        fprintf(stderr, "[smoke] FAIL: no graphics queue family\n");
        free(qfs);
        return 1;
    }
    printf("[smoke] queue family %u flags=0x%x queueCount=%u\n", qf,
           qfs[qf].queueFlags, qfs[qf].queueCount);
    fflush(stdout);
    free(qfs);

    float priority = 1.0f;
    VkDeviceQueueCreateInfo qci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = qf,
        .queueCount = 1,
        .pQueuePriorities = &priority,
    };
    VkPhysicalDeviceFeatures features;
    memset(&features, 0, sizeof(features));
    VkDeviceCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &qci,
        .pEnabledFeatures = &features,
    };
    VkDevice dev = VK_NULL_HANDLE;
    fprintf(stderr, "[smoke] vkCreateDevice...\n");
    fflush(stderr);
    r = vkCreateDevice(phys, &dci, NULL, &dev);
    if (r != VK_SUCCESS) {
        fprintf(stderr, "[smoke] FAIL: vkCreateDevice -> %s (%d)\n",
                vk_result_name(r), (int)r);
        return 1;
    }
    printf("[smoke] DEVICE_OK\n");
    fflush(stdout);

    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(dev, qf, 0, &queue);
    VkCommandPoolCreateInfo cpci = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = qf,
    };
    VkCommandPool pool = VK_NULL_HANDLE;
    VK_CHECK(vkCreateCommandPool(dev, &cpci, NULL, &pool));
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence = VK_NULL_HANDLE;
    VK_CHECK(vkCreateFence(dev, &fci, NULL, &fence));

    int rc = compute_test(phys, dev, queue, pool, fence, dir);
    if (rc == 0)
        rc = pixel_test(phys, dev, queue, pool, fence, dir);

    if (rc == 0)
        printf("SMOKE_ALL_PASS\n");
    else
        printf("SMOKE_FAILED\n");
    fflush(stdout);

    vkDestroyFence(dev, fence, NULL);
    vkDestroyCommandPool(dev, pool, NULL);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(instance, NULL);
    return rc == 0 ? 0 : 1;
}
