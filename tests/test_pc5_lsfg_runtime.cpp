/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Optional Linux check with a private pack, a real Vulkan compute driver
 * and a small offscreen presentation model. No shader or image fixture
 * is embedded. Invoke with an absolute path to the verified .ngp. */
#include "pw_lsfg.cpp"
#include <assert.h>
#include <dlfcn.h>

extern "C" int sceKernelOpen(const char *p, int f, uint16_t m) { return open(p, f, m); }
extern "C" int sceKernelClose(int fd) { return close(fd); }
extern "C" int sceKernelFstat(int fd, struct stat *st) { return fstat(fd, st); }
extern "C" ssize_t sceKernelRead(int fd, void *dst, size_t n) { return read(fd, dst, n); }
extern "C" int sceKernelClockGettime(clockid_t id, struct timespec *ts) { return clock_gettime(id, ts); }

static PFN_vkGetInstanceProcAddr gip;
static PFN_vkGetDeviceProcAddr gdp;
extern "C" PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance i, const char *name) { return gip(i, name); }
extern "C" PFN_vkVoidFunction vk_common_GetDeviceProcAddr(VkDevice d, const char *name) { return gdp(d, name); }

#define INST(n) ((PFN_vk##n)gip(instance, "vk" #n))
#define DEV(n) ((PFN_vk##n)gdp(device, "vk" #n))
static VkDevice device;
static VkQueue queue;
static VkImage images[5];
static VkDeviceMemory backing[5];
static unsigned acquire_count, game_count, added_count;
static bool miss_image, partial, reject_present;
static VkSwapchainKHR handle = (VkSwapchainKHR)(uintptr_t)1;
static uint32_t public_images;
static VkSemaphore own[2][2];

extern "C" uint32_t wsi_videoout_lsfg_register(VkSwapchainKHR h, uint32_t requested,
                                                const VkSemaphore generation[2][2])
{
    assert(h == handle && !public_images && requested == 4 && generation);
    memcpy(own, generation, sizeof(own));
    return public_images = requested;
}
static PFN_vkCmdPipelineBarrier real_barrier;
static PFN_vkResetCommandBuffer real_reset;
static PFN_vkQueueSubmit real_submit;
static unsigned in_recordings, out_recordings;
static unsigned publications;

static VkResult reset_model(VkCommandBuffer cmd, VkCommandBufferResetFlags flags)
{
    if (Context *c = chains[0]) {
        if (cmd == c->before[c->state]) ++in_recordings;
        if (cmd == c->after[c->state]) ++out_recordings;
    }
    return real_reset(cmd, flags);
}

static VkResult submit_model(VkQueue q, uint32_t n, const VkSubmitInfo *submit, VkFence fence)
{
    if (fence && n == 1 && chains[0]) {
        Context *c = chains[0];
        unsigned s = c->state;
        assert(fence == c->fence[s] && submit->signalSemaphoreCount == acquire_count + 1);
        assert(submit->commandBufferCount == 2 + acquire_count + !!acquire_count);
        assert(submit->pCommandBuffers[0] == c->before[s]);
        assert(submit->pCommandBuffers[1] == c->real[s].cmd);
        for (unsigned k = 0; k < acquire_count; ++k) {
            unsigned idx = c->factor == 3 && acquire_count == 1 ? HalfPhase - 1 : k;
            assert(submit->pCommandBuffers[2+k] == c->added[s][idx].cmd);
        }
        if (acquire_count) assert(submit->pCommandBuffers[2+acquire_count] == c->after[s]);
    }
    return real_submit(q, n, submit, fence);
}

static const VkSwapchainCreateInfoKHR *untouched;
static VkResult native_swap(VkDevice, const VkSwapchainCreateInfoKHR *info,
                            const VkAllocationCallbacks *, VkSwapchainKHR *)
{
    assert(info == untouched && !chains[0]);
    return VK_ERROR_FORMAT_NOT_SUPPORTED;
}

static void native_color_test()
{
    assert(!setenv("PW_PC5_LSFG", "2", 1));
    orig_CreateSwapchainKHR = native_swap;
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.minImageCount = 3;
    ci.imageArrayLayers = 1;
    ci.imageExtent = {3840,2160};
    untouched = &ci;
    const VkFormat formats[] = {VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_A2R10G10B10_UNORM_PACK32,
                                VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_B8G8R8A8_UNORM};
    const VkColorSpaceKHR spaces[] = {VK_COLOR_SPACE_HDR10_ST2084_EXT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT,
                                     VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    for (auto fmt : formats) for (auto space : spaces) {
        if (fmt == VK_FORMAT_B8G8R8A8_UNORM && space == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) continue;
        if (fmt == PQ10 && space == VK_COLOR_SPACE_HDR10_ST2084_EXT) continue;
        assert(!supported_format(fmt) || space != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
        ci.imageFormat = fmt;
        ci.imageColorSpace = space;
        assert(ls_CreateSwapchainKHR(device, &ci, nullptr, nullptr) == VK_ERROR_FORMAT_NOT_SUPPORTED);
    }
    untouched = nullptr;
    puts("LSFG leaves mismatched HDR10, scRGB and unsupported swapchains with WSI");
}

/* A quadratic test oracle checks all original pairs independently
 * of the streaming read/write counters used by the runtime. */
static void check_order(const pc5_ls_list &list, const Step *order, const unsigned *physical)
{
    unsigned layers[MaxPasses]{};
    for (unsigned i = 0; i < list.count; ++i) {
        const unsigned pos = order[i].pass;
        assert(pos < list.count && !layers[pos]);
        layers[pos] = order[i].layer + 1;
        if (!i) assert(!order[i].layer);
        else if (order[i].layer == order[i-1].layer)
            assert(list.passes[pos].shader >= list.passes[order[i-1].pass].shader);
        else assert(order[i].layer == order[i-1].layer + 1);
    }
    for (unsigned i = 0; i < list.count; ++i) {
        const auto &a = list.passes[i];
        for (unsigned j = i + 1; j < list.count; ++j) {
            const auto &b = list.passes[j];
            for (unsigned x = 0; x < a.count; ++x) {
                const auto &left = a.binds[x];
                if (!left.kind) continue;
                for (unsigned y = 0; y < b.count; ++y) {
                    const auto &right = b.binds[y];
                    if (!right.kind || (left.kind == 1 && right.kind == 1)) continue;
                    if (physical[left.image] == physical[right.image]) assert(layers[i] < layers[j]);
                }
            }
        }
    }
}

static void scheduler_test()
{
    Placement p[3]{};
    p[0].req.size = p[1].req.size = p[2].req.size = 64;
    p[1].offset = 64;
    p[2].offset = 128;
    assert(disjoint(p, 0, 3, 192));
    assert(!disjoint(p, 0, 3, 191));
    p[2].offset = 127;
    assert(!disjoint(p, 0, 3, 192));
    p[2].offset = UINT64_MAX - 3;
    assert(!disjoint(p, 0, 3, UINT64_MAX));
    Context c{};
    c.objects = 6;
    c.history[0] = 1;
    c.history[1] = 2;
    c.output[0] = 3;
    c.output[1] = 4;
    c.index[5] = 5;
    pc5_ls_image resources[6]{};
    for (unsigned i = 1; i < 5; ++i) resources[i].role = i;
    pc5_ls_graph g{};
    g.count = 6;
    g.images = resources;
    pc5_ls_pass passes[8]{};
    const unsigned image[] = {0, 0, 5, 0, 5, 0, 4, 2};
    const unsigned kind[] = {1, 2, 2, 1, 1, 2, 2, 2};
    for (unsigned i = 0; i < 8; ++i) {
        passes[i].shader = 7 - i;
        passes[i].count = 1;
        passes[i].binds[0].image = image[i];
        passes[i].binds[0].kind = kind[i];
    }
    pc5_ls_list list{8, passes};
    Step order[MaxPasses];
    unsigned physical[MaxResources];
    for (unsigned s = 0; s < 2; ++s) {
        assert(!plan(&c, g, s, 0, list, physical, order));
        for (unsigned k = 1; k <= 2; ++k) {
            assert(plan(&c, g, s, k, list, physical, order));
            assert(physical[1] == c.history[s] && physical[3] == c.history[s ^ 1]);
            assert(physical[2] == c.output[k-1] && physical[4] == c.output[0]);
            check_order(list, order, physical);
            /* Scratch and phase one share a physical image. In phase
             * two these two writes are independent. */
            for (const Step *it = order; it < order + list.count; ++it)
                if (it->pass == 7) assert(it->layer == (k == 1 ? 1 : 0));
        }
    }
    passes[6].binds[0].kind = 1;
    assert(!plan(&c, g, 0, 1, list, physical, order));
    puts("LSFG verified disjoint backing, history rotation, aliases and RAW, WAR, WAW ordering");
}

static void verify_schedule(Context *c)
{
    pc5_ls_graph g{};
    void *pack = read_pack(&g, c->extent);
    assert(pack);
    for (unsigned s = 0; s < 2; ++s) {
        for (unsigned k = 0; k < phases(c->factor); ++k) {
            const auto &list = k ? g.added[s] : g.real[s];
            const auto &batch = k ? c->added[s][k-1] : c->real[s];
            Step order[MaxPasses];
            unsigned physical[MaxResources];
            assert(plan(c, g, s, k, list, physical, order));
            check_order(list, order, physical);
            assert(batch.count == list.count);
            for (unsigned n = 0; n < list.count; ++n) {
                const auto &op = batch.ops[n];
                const auto &pass = list.passes[order[n].pass];
                assert(op.shader == pass.shader && op.x == pass.gx && op.y == pass.gy);
                assert(op.barrier == (n && order[n].layer != order[n-1].layer));
                unsigned count = 0;
                for (unsigned i = 0; i < pass.count; ++i) {
                    const auto &b = pass.binds[i];
                    if (b.kind == 2) {
                        assert(count < op.count);
                        assert(op.writes[count++] == physical[b.image]);
                    }
                }
                assert(count == op.count);
            }
        }
    }
    const bool large = c->extent.width == 3840;
    assert(c->scheduled == 2 * ((large ? 332 : 300) + phases(c->factor) - 1));
    assert(c->barriers == 2u * ((large ? 270 : 245) + phases(c->factor) - 1));
    assert(c->pipelines == 2 * ((large ? 292 : 265) + 2 * (phases(c->factor) - 1)));
    free(pack);
}

/* Offscreen targets have no presentation engine. Model PRESENT using
 * GENERAL on these regular images. Keep the actual barriers. */
static void barrier_model(VkCommandBuffer cmd, VkPipelineStageFlags src, VkPipelineStageFlags dst,
                          VkDependencyFlags flags, uint32_t nm, const VkMemoryBarrier *memory,
                          uint32_t nb, const VkBufferMemoryBarrier *buffers, uint32_t ni,
                          const VkImageMemoryBarrier *img)
{
    VkImageMemoryBarrier value{};
    if (src == Compute && dst == Compute) {
        assert(!nm && !nb && ni && ni <= 32);
        ++publications;
        for (unsigned i = 0; i < ni; ++i) {
            const auto &b = img[i];
            assert(b.image && b.oldLayout == VK_IMAGE_LAYOUT_GENERAL && b.newLayout == b.oldLayout);
            assert(b.srcAccessMask == VK_ACCESS_SHADER_WRITE_BIT && b.dstAccessMask == ShaderRW);
            assert(b.srcQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED && b.srcQueueFamilyIndex == b.dstQueueFamilyIndex);
            assert(b.subresourceRange.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT);
            assert(b.subresourceRange.levelCount == 1 && b.subresourceRange.layerCount == 1);
            for (unsigned j = 0; j < i; ++j) assert(b.image != img[j].image);
        }
    } else if (ni) {
        assert(ni == 1);
        value = *img;
        if (value.oldLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) value.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        if (value.newLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) value.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        img = &value;
    }
    real_barrier(cmd, src, dst, flags, nm, memory, nb, buffers, ni, img);
}

static VkResult create_swap(VkDevice d, const VkSwapchainCreateInfoKHR *info,
                            const VkAllocationCallbacks *, VkSwapchainKHR *result)
{
    assert(d == device && info->minImageCount <= 5 && info->presentMode == VK_PRESENT_MODE_FIFO_KHR);
    assert((info->imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) && (info->imageUsage & VK_IMAGE_USAGE_TRANSFER_DST_BIT));
    *result = handle;
    return VK_SUCCESS;
}

static void destroy_swap(VkDevice d, VkSwapchainKHR h, const VkAllocationCallbacks *)
{
    assert(d == device && h == handle && public_images == 4);
    public_images = 0;
}

static VkResult swap_images(VkDevice d, VkSwapchainKHR h, uint32_t *count, VkImage *out)
{
    assert(d == device && h == handle && *count >= 5 && !public_images);
    *count = 5;
    memcpy(out, images, sizeof(images));
    return VK_SUCCESS;
}

static VkResult acquire_image(VkDevice d, VkSwapchainKHR h, uint64_t timeout, VkSemaphore signal,
                              VkFence fence, uint32_t *index)
{
    assert(d == device && h == handle && !timeout && signal && !fence);
    assert(public_images == 4 && (signal == own[0][0] || signal == own[0][1] ||
                                  signal == own[1][0] || signal == own[1][1]));
    if (miss_image || (partial && acquire_count)) return VK_NOT_READY;
    assert(acquire_count < 2);
    *index = ++acquire_count;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &signal;
    return vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE);
}

static VkResult consume(VkQueue q, const VkPresentInfoKHR *info)
{
    assert(q == queue && info->waitSemaphoreCount == 1 && info->swapchainCount == 1);
    assert(info->pSwapchains[0] == handle);
    VkPipelineStageFlags wait = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = info->pWaitSemaphores;
    submit.pWaitDstStageMask = &wait;
    return vkQueueSubmit(q, 1, &submit, VK_NULL_HANDLE);
}

static VkResult game_present(VkQueue q, const VkPresentInfoKHR *info)
{
    assert(info->pImageIndices[0] == 0 && info->pResults);
    ++game_count;
    return *info->pResults = consume(q, info);
}

static VkResult added_present(VkQueue q, const VkPresentInfoKHR *info)
{
    assert(info->pImageIndices[0] && info->pImageIndices[0] <= acquire_count && !info->pResults);
    assert(consume(q, info) == VK_SUCCESS);
    if (reject_present) return VK_ERROR_OUT_OF_DATE_KHR;
    ++added_count;
    return VK_SUCCESS;
}

static void exercise(VkPhysicalDevice physical, unsigned width, unsigned height, unsigned scale,
                     VkFormat format = VK_FORMAT_B8G8R8A8_UNORM)
{
    assert(!setenv("PW_PC5_LSFG", scale == 2 ? "2" : "3", 1));
    Context *scratch = (Context *)calloc(1, sizeof(Context));
    assert(scratch);
    scratch->device = device;
    scratch->physical = physical;
    vkGetPhysicalDeviceMemoryProperties(physical, &scratch->memory);
    VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    const bool bgra = format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB;
    const bool hdr = format == PQ10;
    image.format = format;
    image.imageType = VK_IMAGE_TYPE_2D;
    image.extent = {width,height,1};
    image.mipLevels = image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    for (unsigned i = 0; i < 5; ++i) {
        assert(vkCreateImage(device, &image, nullptr, &images[i]) == VK_SUCCESS);
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(device, images[i], &req);
        assert(alloc(scratch, req.size, type_for(scratch, req.memoryTypeBits, 0), &backing[i]));
        assert(vkBindImageMemory(device, images[i], backing[i], 0) == VK_SUCCESS);
    }
    VkSwapchainCreateInfoKHR create{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    create.minImageCount = 4;
    create.imageFormat = image.format;
    create.imageColorSpace = hdr ? VK_COLOR_SPACE_HDR10_ST2084_EXT : VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    create.imageArrayLayers = 1;
    create.imageExtent = {width, height};
    VkSwapchainKHR swap;
    assert(ls_CreateSwapchainKHR(device, &create, nullptr, &swap) == VK_SUCCESS && chains[0]);
    assert(chains[0]->factor == scale);
    assert(chains[0]->image_count == 5 && public_images == 4);
    verify_schedule(chains[0]);
    publications = in_recordings = out_recordings = 0;
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    assert(vkCreateCommandPool(device, &pool, nullptr, &scratch->pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    command.commandPool = scratch->pool;
    command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command.commandBufferCount = 1;
    VkCommandBuffer cmd;
    assert(vkAllocateCommandBuffers(device, &command, &cmd) == VK_SUCCESS);
    VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer.size = 24576;
    buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    assert(vkCreateBuffer(device, &buffer, nullptr, &scratch->constants) == VK_SUCCESS);
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, scratch->constants, &req);
    assert(alloc(scratch, req.size, type_for(scratch, req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT), &scratch->uniforms));
    assert(vkBindBufferMemory(device, scratch->constants, scratch->uniforms, 0) == VK_SUCCESS);
    void *ptr;
    assert(vkMapMemory(device, scratch->uniforms, 0, buffer.size, 0, &ptr) == VK_SUCCESS);
    auto *bytes = (uint8_t *)ptr;
    const unsigned codes = hdr ? 1024 : 256;
    for (unsigned i = 0; i < codes; ++i) {
        if (hdr) {
            const uint32_t word = i | ((i ^ 71u) << 10) | ((1023u - i) << 20) | (3u << 30);
            memcpy(bytes + 1024 + 4*i, &word, 4);
            continue;
        }
        bytes[1024+4*i] = i;
        bytes[1025+4*i] = i ^ 71;
        bytes[1026+4*i] = 255-i;
        bytes[1027+4*i] = 255;
    }
    VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    assert(vkCreateSemaphore(device, &sem, nullptr, &scratch->shown[0]) == VK_SUCCESS);

    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    uint32_t frame = 0;
    VkResult status;
    VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    present.swapchainCount = present.waitSemaphoreCount = 1;
    present.pSwapchains = &swap;
    present.pImageIndices = &frame;
    present.pWaitSemaphores = &scratch->shown[0];
    present.pResults = &status;
    unsigned initial_game = game_count, initial_added = added_count;
    for (unsigned it = 0; it < 7; ++it) {
        miss_image = it == 3;
        partial = it == 5;
        reject_present = it == 6;
        acquire_count = 0;
        assert(vkResetCommandBuffer(cmd, 0) == VK_SUCCESS && vkBeginCommandBuffer(cmd, &begin) == VK_SUCCESS);
        transition(cmd, images[0], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
        VkClearColorValue color{};
        color.float32[3] = 1.0f;
        vkCmdClearColorImage(cmd, images[0], VK_IMAGE_LAYOUT_GENERAL, &color, 1, &Color);
        memory_barrier(cmd, Transfer, Transfer, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        VkBufferImageCopy region{};
        region.bufferOffset = 1024;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {codes,1,1};
        vkCmdCopyBufferToImage(cmd, scratch->constants, images[0], VK_IMAGE_LAYOUT_GENERAL, 1, &region);
        const uint8_t red = 51 * (1 + it % 3);
        for (unsigned p = 0; p < 32 * 32; ++p) {
            if (hdr) {
                const uint32_t word = (red * 4u + 1u) | (3u << 30);
                memcpy(bytes + 8192 + p*4, &word, 4);
                continue;
            }
            bytes[8192+4*p+0] = bgra ? 0 : red;
            bytes[8192+4*p+1] = 0;
            bytes[8192+4*p+2] = bgra ? red : 0;
            bytes[8192+4*p+3] = 255;
        }
        region.bufferOffset = 8192;
        region.imageOffset = {(int)width/2-16, (int)height/2-16, 0};
        region.imageExtent = {32,32,1};
        vkCmdCopyBufferToImage(cmd, scratch->constants, images[0], VK_IMAGE_LAYOUT_GENERAL, 1, &region);
        memory_barrier(cmd, Transfer, Transfer, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        assert(vkEndCommandBuffer(cmd) == VK_SUCCESS);
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &scratch->shown[0];
        assert(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS);
        const VkResult rc = ls_QueuePresentKHR(queue, &present);
        assert(publications == chains[0]->barriers);
        assert(rc == status && rc == (reject_present ? VK_ERROR_OUT_OF_DATE_KHR : VK_SUCCESS));
        assert(vkDeviceWaitIdle(device) == VK_SUCCESS);
        uint64_t frames, generated;
        assert(pw_framegen_counts(&frames, &generated) == !reject_present);
        assert(frames == game_count && generated == added_count);
        assert(acquire_count == (it && !miss_image ? (partial ? 1 : scale - 1) : 0));
        if (reject_present) continue;
        assert(vkResetCommandBuffer(cmd, 0) == VK_SUCCESS && vkBeginCommandBuffer(cmd, &begin) == VK_SUCCESS);
        for (unsigned k = 0; k < acquire_count; ++k) {
            region.bufferOffset = k * 64;
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageOffset = {(int)width / 2, (int)height / 2, 0};
            region.imageExtent = {1,1,1};
            memory_barrier(cmd, Transfer, Transfer, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
            DEV(CmdCopyImageToBuffer)(cmd, images[k + 1], VK_IMAGE_LAYOUT_GENERAL, scratch->constants, 1, &region);
        }
        const Context *c = chains[0];
        if (hdr && acquire_count) {
            region.imageOffset = {};
            region.imageExtent = {codes,1,1};
            region.bufferOffset = 16384;
            DEV(CmdCopyImageToBuffer)(cmd, images[1], VK_IMAGE_LAYOUT_GENERAL, scratch->constants, 1, &region);
        }
        region.bufferOffset = 12288;
        region.imageOffset = {};
        region.imageExtent = {codes,1,1};
        memory_barrier(cmd, Compute | Transfer, Transfer, ShaderRW | VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_ACCESS_TRANSFER_READ_BIT);
        DEV(CmdCopyImageToBuffer)(cmd, c->tex[c->history[c->state ^ 1]].image,
                                   VK_IMAGE_LAYOUT_GENERAL, scratch->constants, 1, &region);
        memory_barrier(cmd, Transfer, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT);
        assert(vkEndCommandBuffer(cmd) == VK_SUCCESS);
        submit.signalSemaphoreCount = 0;
        assert(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS && vkDeviceWaitIdle(device) == VK_SUCCESS);
        assert(!memcmp(bytes+1024,bytes+12288,4*codes));
        if (hdr && acquire_count) {
            // A static ramp exercises quantization across the entire PQ range.
            unsigned max_error = 0, changed = 0;
            for (unsigned x=0; x<codes; ++x) {
                uint32_t raw;
                memcpy(&raw, bytes + 16384 + 4*x, 4);
                unsigned r = raw & 1023u;
                unsigned error = x >= r ? x-r : r-x;
                if (error > max_error) max_error = error;
                changed += error > 0;
            }
            // The monotonically increasing PQ red ramp is static
            // even on the first interpolation during flow warm-up.
            assert(max_error == 0 && changed == 0);
            printf("PQ ramp static max error=%u changed=%u\n",max_error,changed);
        }
        for (unsigned k = 0; k < acquire_count; ++k) {
            const auto *pixel = (const uint8_t *)ptr + 64 * k;
            if (hdr) {
                uint32_t word;
                memcpy(&word,pixel,4);
                assert((word & 1023u) > (red-51)*4u+1 && (word & 1023u) < red*4u+1);
                assert(!(word & 0x3ffffc00u) && word >> 30 == 3);
                continue;
            }
            assert(pixel[bgra ? 2 : 0] > red - 51 && pixel[bgra ? 2 : 0] < red);
            assert(!pixel[1] && !pixel[bgra ? 0 : 2] && pixel[3] == 255);
        }
    }
    assert(game_count == initial_game + 7 && added_count == initial_added + 3 * (scale - 1) + 1);
    assert(in_recordings == 3 && out_recordings == (scale == 3 ? 3u : 2u));
    /* Exercise the presentation transfer in isolation with all code
     * values, including dark gradients. Change target indices to force
     * replacement of both cached destinations. */
    Context *c = chains[0];
    const uint32_t targets[2] = {4,3};
    const unsigned n = scale-1;
    assert(copy_out(c,n,targets));
    VkBufferImageCopy ramp{};
    ramp.bufferOffset = 1024;
    ramp.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    ramp.imageExtent = {codes,1,1};
    // Supply codes as written by the in-place output stage.
    if (bgra) {
        for (unsigned j=0; j<256; ++j) {
            bytes[1024+4*j] = 255-j;
            bytes[1024+4*j+2] = j;
        }
    }
    assert(vkResetCommandBuffer(cmd,0)==VK_SUCCESS && vkBeginCommandBuffer(cmd,&begin)==VK_SUCCESS);
    memory_barrier(cmd,Compute|Transfer,Transfer,ShaderRW|VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_ACCESS_TRANSFER_WRITE_BIT);
    for (unsigned i=0; i<n; ++i)
        vkCmdCopyBufferToImage(cmd,scratch->constants,c->tex[c->output[i]].image,VK_IMAGE_LAYOUT_GENERAL,1,&ramp);
    memory_barrier(cmd,Transfer,Transfer,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT);
    assert(vkEndCommandBuffer(cmd)==VK_SUCCESS);
    const VkCommandBuffer transfer[] = {cmd,c->after[c->state]};
    submit.commandBufferCount = 2;
    submit.pCommandBuffers = transfer;
    submit.signalSemaphoreCount = 0;
    assert(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE)==VK_SUCCESS && vkDeviceWaitIdle(device)==VK_SUCCESS);
    assert(vkResetCommandBuffer(cmd,0)==VK_SUCCESS && vkBeginCommandBuffer(cmd,&begin)==VK_SUCCESS);
    memory_barrier(cmd,Transfer,Transfer,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT);
    for (unsigned i=0; i<n; ++i) {
        ramp.bufferOffset = 12288+i*4096;
        DEV(CmdCopyImageToBuffer)(cmd,images[targets[i]],VK_IMAGE_LAYOUT_GENERAL,scratch->constants,1,&ramp);
    }
    memory_barrier(cmd,Transfer,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT);
    assert(vkEndCommandBuffer(cmd)==VK_SUCCESS);
    submit.commandBufferCount = 1;
    assert(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE)==VK_SUCCESS && vkDeviceWaitIdle(device)==VK_SUCCESS);
    for (unsigned i=0; i<n; ++i)
        for (unsigned j=0; j<codes; ++j) {
            const uint8_t *pixel = bytes+12288+i*4096+j*4;
            if (hdr) { assert(!memcmp(pixel, bytes+1024+4*j, 4)); continue; }
            assert(pixel[bgra ? 2 : 0]==j && pixel[1]==(j^71) && pixel[bgra ? 0 : 2]==255-j && pixel[3]==255);
        }
    vkUnmapMemory(device, scratch->uniforms);
    ls_DestroySwapchainKHR(device, swap, nullptr);
    assert(!chains[0]);
    destroy(scratch);
    for (unsigned i = 0; i < 5; ++i) {
        vkDestroyImage(device, images[i], nullptr);
        vkFreeMemory(device, backing[i], nullptr);
    }
    printf("LSFG %ux%u x%u format=%d passed compute, all %u codes, transfer reuse, partial and failed presents\n",
           width, height, scale, (int)format, codes);
}

int main(int argc, char **argv)
{
    scheduler_test();
    native_color_test();
    if (argc == 1) return 0;
    assert(argc == 2 && argv[1][0] == '/');
    assert(!setenv("PW_PC5_LSFG_PACK", argv[1], 1));
    void *lib = dlopen("libvulkan.so.1", RTLD_NOW);
    assert(lib);
    gip = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    assert(gip);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ic{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ic.pApplicationInfo = &app;
    const char *instance_extensions[] = {"VK_KHR_surface"};
    ic.enabledExtensionCount = 1;
    ic.ppEnabledExtensionNames = instance_extensions;
    assert(INST(CreateInstance)(&ic, nullptr, &instance) == VK_SUCCESS);
    gdp = INST(GetDeviceProcAddr);
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    uint32_t n = 1;
    assert(INST(EnumeratePhysicalDevices)(instance, &n, &physical) == VK_SUCCESS);
    float priority = 1.0f;
    VkDeviceQueueCreateInfo qc{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qc.queueCount = 1;
    qc.pQueuePriorities = &priority;
    const char *extensions[] = {"VK_KHR_swapchain"};
    VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dc.queueCreateInfoCount = 1;
    dc.pQueueCreateInfos = &qc;
    dc.enabledExtensionCount = 1;
    dc.ppEnabledExtensionNames = extensions;
    orig_CreateDevice = INST(CreateDevice);
    assert(ls_CreateDevice(physical, &dc, nullptr, &device) == VK_SUCCESS && devices[0].physical == physical);
    orig_GetDeviceQueue = DEV(GetDeviceQueue);
    orig_DestroyDevice = DEV(DestroyDevice);
    ls_GetDeviceQueue(device, 0, 0, &queue);
    assert(load_dispatch(device));
    real_reset = vkResetCommandBuffer;
    vkResetCommandBuffer = reset_model;
    real_submit = vkQueueSubmit;
    vkQueueSubmit = submit_model;
    orig_CreateSwapchainKHR = create_swap;
    orig_DestroySwapchainKHR = destroy_swap;
    orig_QueuePresentKHR = game_present;
    raw_QueuePresentKHR = added_present;
    vkGetSwapchainImagesKHR = swap_images;
    vkAcquireNextImageKHR = acquire_image;
    real_barrier = vkCmdPipelineBarrier;
    vkCmdPipelineBarrier = barrier_model;
    exercise(physical, 1920, 1080, 3, PQ10);
    exercise(physical, 2560, 1440, 2, PQ10);
    exercise(physical, 3840, 2160, 2, PQ10);
    exercise(physical, 1920, 1080, 3);
    exercise(physical, 1920, 1080, 3, VK_FORMAT_B8G8R8A8_SRGB);
    exercise(physical, 1920, 1080, 2, VK_FORMAT_R8G8B8A8_SRGB);
    exercise(physical, 1920, 1080, 2, VK_FORMAT_R8G8B8A8_UNORM);
    exercise(physical, 2560, 1440, 2);
    exercise(physical, 3840, 2160, 3);
    ls_DestroyDevice(device, nullptr);
    INST(DestroyInstance)(instance, nullptr);
    dlclose(lib);
    return 0;
}
