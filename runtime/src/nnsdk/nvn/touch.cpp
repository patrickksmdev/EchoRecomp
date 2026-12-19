// Controles táctiles en pantalla (ver touch.h). La CPU dibuja una superficie RGBA premultiplicada y un pase Vulkan
// transparente la compone sobre el frame; el scissor limita el pase a la caja de cada control (en una pantalla 20:9 el
// pase completo costaría más de lo que parece). Solo se redibuja la superficie cuando el loader avisa de un cambio.

#include "nnsdk/nvn/touch.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "nnsdk/host.h"
#include "nnsdk/nvn/font5x7.h"
#include "nnsdk/nvn/nvn.h"
#include "nnsdk/nvn/shaders/touch_spirv.h"
#include "nnsdk/nvn/vk.h"
#include "nnsdk/runtime.h"
#include "nnsdk/touch_layout.h"

namespace nvn::touch {
namespace {

using namespace nnsdk::touch;

constexpr int kStaging = 8;  // anillo de staging: el upload cambia poco, pero con LSFG hay varios frames en vuelo
constexpr int kMaxScissor = 30;  // 2 sticks + 4 botones + 4 cruceta + 6 hombros/menu + menú + 2 grupos + 5 botones del editor

struct Color {
    uint8_t r, g, b, a;
};

// Colores más opacos y con borde claro: en la pantalla brillante del POCO los controles anteriores se confundían con el
// frame y parecían estar detrás del juego. El relleno sigue siendo oscuro para no tapar la escena, pero el contorno y las
// letras son casi sólidos.
constexpr Color kOutline{0, 0, 0, 190};
constexpr Color kStickBase{8, 12, 20, 170};
constexpr Color kStickEdge{235, 240, 255, 230};
constexpr Color kKnob{235, 240, 250, 225};
constexpr Color kKnobEdge{255, 255, 255, 255};
constexpr Color kKnobActive{82, 174, 255, 245};
constexpr Color kKnobEdgeActive{255, 255, 255, 255};
constexpr Color kButtonFill{8, 12, 20, 210};
constexpr Color kButtonPressed{72, 102, 160, 240};
constexpr Color kButtonEdge{245, 248, 255, 245};
constexpr Color kButtonPressedEdge{255, 255, 255, 255};
constexpr Color kText{255, 255, 255, 255};
constexpr Color kTextDark{10, 12, 18, 255};
constexpr Color kGroupEdge{255, 220, 90, 220};  // marco del editor: A/B/X/Y y la cruceta van juntos
constexpr Color kResetEdge{255, 130, 110, 245};  // botón RESET del editor / error al guardar
constexpr Color kSavedEdge{120, 230, 140, 245};  // el botón SAVE cambia a SAVED al escribir el archivo
constexpr Color kExitEdge{120, 185, 255, 245};   // botón EXIT del editor
constexpr Color kFace[4] = {
    {232, 74, 74, 235},   // A
    {246, 206, 74, 235},  // B
    {82, 142, 246, 235},  // X
    {82, 206, 112, 235},  // Y
};

uint32_t find_memory(uint32_t bits, VkMemoryPropertyFlags props) {
    const VkPhysicalDeviceMemoryProperties& m = vk()->memory;
    for (uint32_t k = 0; k < m.memoryTypeCount; k++)
        if ((bits & (1u << k)) && (m.memoryTypes[k].propertyFlags & props) == props) return k;
    return UINT32_MAX;
}

bool supported_format(VkFormat f) {
    return f == VK_FORMAT_R8G8B8A8_UNORM || f == VK_FORMAT_B8G8R8A8_UNORM || f == VK_FORMAT_R8G8B8A8_SRGB ||
           f == VK_FORMAT_B8G8R8A8_SRGB;
}

bool is_srgb(VkFormat f) { return f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_SRGB; }

void image_barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout old_layout, VkImageLayout new_layout,
                   VkAccessFlags src_access, VkAccessFlags dst_access, VkPipelineStageFlags src_stage,
                   VkPipelineStageFlags dst_stage) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = src_access;
    b.dstAccessMask = dst_access;
    b.oldLayout = old_layout;
    b.newLayout = new_layout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

// Lienzo RGBA premultiplicado. Si el swapchain es sRGB, los colores se convierten a lineal antes de premultiplicar: el
// hardware vuelve a codificarlos al escribir y el resultado no sale lavado.
class Canvas {
public:
    Canvas(uint8_t* data, int w, int h, bool srgb) : data_(data), w_(w), h_(h), srgb_(srgb) {}

    // Multiplicador de opacidad para el control que se esté dibujando. El marco del editor y la barra de botones
    // siempre vuelven a 1, para que no se pierdan cuando el control elegido es casi transparente.
    void set_alpha(float a) { alpha_ = std::clamp(a, 0.0f, 1.0f); }

    void circle(float cx, float cy, float r, Color c) {
        if (r <= 0) return;
        const int x0 = std::max(0, static_cast<int>(std::floor(cx - r - 1)));
        const int y0 = std::max(0, static_cast<int>(std::floor(cy - r - 1)));
        const int x1 = std::min(w_ - 1, static_cast<int>(std::ceil(cx + r + 1)));
        const int y1 = std::min(h_ - 1, static_cast<int>(std::ceil(cy + r + 1)));
        for (int y = y0; y <= y1; y++) {
            for (int x = x0; x <= x1; x++) {
                const float dx = (x + 0.5f) - cx, dy = (y + 0.5f) - cy;
                const float d = std::sqrt(dx * dx + dy * dy);
                const float cov = std::clamp(r + 0.5f - d, 0.0f, 1.0f);
                if (cov > 0) put(x, y, c, static_cast<int>(std::lround(c.a * cov)));
            }
        }
    }

    void ring(float cx, float cy, float r, float thickness, Color c) {
        const float inner = r - std::max(1.0f, thickness);
        const int x0 = std::max(0, static_cast<int>(std::floor(cx - r - 1)));
        const int y0 = std::max(0, static_cast<int>(std::floor(cy - r - 1)));
        const int x1 = std::min(w_ - 1, static_cast<int>(std::ceil(cx + r + 1)));
        const int y1 = std::min(h_ - 1, static_cast<int>(std::ceil(cy + r + 1)));
        for (int y = y0; y <= y1; y++) {
            for (int x = x0; x <= x1; x++) {
                const float dx = (x + 0.5f) - cx, dy = (y + 0.5f) - cy;
                const float d = std::sqrt(dx * dx + dy * dy);
                const float outer = std::clamp(r + 0.5f - d, 0.0f, 1.0f);
                const float inner_cov = inner > 0 ? std::clamp(inner + 0.5f - d, 0.0f, 1.0f) : 0.0f;
                const float cov = std::max(0.0f, outer - inner_cov);
                if (cov > 0) put(x, y, c, static_cast<int>(std::lround(c.a * cov)));
            }
        }
    }

    void round_rect(float x, float y, float w, float h, float radius, Color c) {
        if (w <= 0 || h <= 0) return;
        radius = std::clamp(radius, 0.0f, std::min(w, h) * 0.5f);
        const float cx = x + w * 0.5f, cy = y + h * 0.5f;
        const float hx = w * 0.5f - radius, hy = h * 0.5f - radius;
        const int x0 = std::max(0, static_cast<int>(std::floor(x - 1)));
        const int y0 = std::max(0, static_cast<int>(std::floor(y - 1)));
        const int x1 = std::min(w_ - 1, static_cast<int>(std::ceil(x + w + 1)));
        const int y1 = std::min(h_ - 1, static_cast<int>(std::ceil(y + h + 1)));
        for (int yy = y0; yy <= y1; yy++) {
            for (int xx = x0; xx <= x1; xx++) {
                const float dx = std::max(std::abs((xx + 0.5f) - cx) - hx, 0.0f);
                const float dy = std::max(std::abs((yy + 0.5f) - cy) - hy, 0.0f);
                const float d = std::sqrt(dx * dx + dy * dy) - radius;
                const float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
                if (cov > 0) put(xx, yy, c, static_cast<int>(std::lround(c.a * cov)));
            }
        }
    }

    void round_rect_border(float x, float y, float w, float h, float radius, float border, Color edge, Color fill) {
        round_rect(x, y, w, h, radius, edge);
        const float b = std::max(1.5f, border);
        if (w > b * 2 && h > b * 2)
            round_rect(x + b, y + b, w - b * 2, h - b * 2, std::max(0.0f, radius - b), fill);
    }

    // Solo el contorno (sin relleno): el marco de los grupos del editor no debe tapar los botones.
    void round_rect_outline(float x, float y, float w, float h, float radius, float border, Color c) {
        if (w <= 0 || h <= 0) return;
        radius = std::clamp(radius, 0.0f, std::min(w, h) * 0.5f);
        const float b = std::max(1.5f, border);
        const float ix = x + b, iy = y + b, iw = w - b * 2, ih = h - b * 2;
        const float ir = std::max(0.0f, radius - b);
        const float ocx = x + w * 0.5f, ocy = y + h * 0.5f;
        const float ohx = w * 0.5f - radius, ohy = h * 0.5f - radius;
        const float icx = ix + iw * 0.5f, icy = iy + ih * 0.5f;
        const float ihx = iw * 0.5f - ir, ihy = ih * 0.5f - ir;
        const int x0 = std::max(0, static_cast<int>(std::floor(x - 1)));
        const int y0 = std::max(0, static_cast<int>(std::floor(y - 1)));
        const int x1 = std::min(w_ - 1, static_cast<int>(std::ceil(x + w + 1)));
        const int y1 = std::min(h_ - 1, static_cast<int>(std::ceil(y + h + 1)));
        for (int yy = y0; yy <= y1; yy++) {
            for (int xx = x0; xx <= x1; xx++) {
                const float px = xx + 0.5f, py = yy + 0.5f;
                const float odx = std::max(std::abs(px - ocx) - ohx, 0.0f);
                const float ody = std::max(std::abs(py - ocy) - ohy, 0.0f);
                const float outer = std::clamp(0.5f - (std::sqrt(odx * odx + ody * ody) - radius), 0.0f, 1.0f);
                if (outer <= 0) continue;
                float inner = 0;
                if (iw > 0 && ih > 0) {
                    const float idx = std::max(std::abs(px - icx) - ihx, 0.0f);
                    const float idy = std::max(std::abs(py - icy) - ihy, 0.0f);
                    inner = std::clamp(0.5f - (std::sqrt(idx * idx + idy * idy) - ir), 0.0f, 1.0f);
                }
                const float cov = std::max(0.0f, outer - inner);
                if (cov > 0) put(xx, yy, c, static_cast<int>(std::lround(c.a * cov)));
            }
        }
    }

    void text(float x, float y, int scale, const char* s, Color c) {
        if (scale < 1) scale = 1;
        for (; s && *s; s++, x += 6.0f * scale) {
            if (*s == ' ') continue;
            const nvn::font::Glyph* glyph = nullptr;
            for (const auto& g : nvn::font::kFont)
                if (g.c == *s) {
                    glyph = &g;
                    break;
                }
            if (!glyph) continue;
            for (int row = 0; row < 7; row++) {
                for (int col = 0; col < 5; col++) {
                    if (!(glyph->rows[row] & (1u << (4 - col)))) continue;
                    const int gx = static_cast<int>(std::lround(x)) + col * scale;
                    const int gy = static_cast<int>(std::lround(y)) + row * scale;
                    for (int yy = 0; yy < scale; yy++)
                        for (int xx = 0; xx < scale; xx++) put(gx + xx, gy + yy, c, c.a);
                }
            }
        }
    }

    void text_center(float cx, float cy, int scale, const char* s, Color c) {
        int chars = 0;
        for (const char* p = s; p && *p; p++) chars++;
        const float tw = chars ? chars * 6.0f * scale - scale : 0.0f;
        const float th = 7.0f * scale;
        text(cx - tw * 0.5f, cy - th * 0.5f, scale, s, c);
    }

private:
    static int linear(int c) {
        static const std::array<uint8_t, 256> table = [] {
            std::array<uint8_t, 256> t{};
            for (int i = 0; i < 256; i++) {
                const float s = i / 255.0f;
                const float l = s <= 0.04045f ? s / 12.92f : std::pow((s + 0.055f) / 1.055f, 2.4f);
                t[i] = static_cast<uint8_t>(std::lround(std::clamp(l, 0.0f, 1.0f) * 255.0f));
            }
            return t;
        }();
        return table[c];
    }

    void put(int x, int y, Color c, int alpha) {
        if (x < 0 || y < 0 || x >= w_ || y >= h_ || alpha <= 0) return;
        alpha = static_cast<int>(std::lround(alpha * alpha_));
        if (alpha <= 0) return;
        if (alpha > 255) alpha = 255;
        int r = c.r, g = c.g, b = c.b;
        if (srgb_) {
            r = linear(r);
            g = linear(g);
            b = linear(b);
        }
        const int inv = 255 - alpha;
        uint8_t* p = data_ + (static_cast<size_t>(y) * w_ + x) * 4;
        p[0] = static_cast<uint8_t>(std::min(255, r * alpha / 255 + p[0] * inv / 255));
        p[1] = static_cast<uint8_t>(std::min(255, g * alpha / 255 + p[1] * inv / 255));
        p[2] = static_cast<uint8_t>(std::min(255, b * alpha / 255 + p[2] * inv / 255));
        p[3] = static_cast<uint8_t>(std::min(255, alpha + p[3] * inv / 255));
    }

    uint8_t* data_;
    int w_, h_;
    bool srgb_;
    float alpha_ = 1.0f;
};

class Overlay {
public:
    void record(VkCommandBuffer cmd, VkImage image, VkExtent2D extent, VkFormat format) {
        if (failed_ || !vk() || !vk()->device) return;
        NnsdkInput* in = nnsdk::host().input;
        if (!in || !supported_format(format)) return;
        const bool visible = in->touch_controls_visible.load(std::memory_order_acquire) != 0;
        const bool panel = in->hud_panel_open.load(std::memory_order_acquire) != 0;
        const bool edit = in->touch_layout_edit.load(std::memory_order_acquire) != 0;
        if (!visible || panel) {
            shown_ = false;
            return;
        }
        if (!ensure_target(image, extent, format)) return;

        const uint32_t serial = in->touch_controls_serial.load(std::memory_order_acquire);
        const uint32_t layout_serial = in->touch_layout_serial.load(std::memory_order_acquire);
        if (!drawn_ || !shown_ || serial != last_serial_ || layout_serial != last_layout_serial_ || edit != last_edit_) {
            draw_cpu(*in, extent);
            upload(cmd);
            drawn_ = true;
            last_serial_ = serial;
            last_layout_serial_ = layout_serial;
            last_edit_ = edit;
        }
        shown_ = true;
        render(cmd, image, extent, edit, *in);
    }

    void reset() {
        VkContext* c = vk();
        if (!c || !c->device) {
            destroy();
            return;
        }
        vkDeviceWaitIdle(c->device);
        destroy();
        failed_ = false;
        logged_ = false;
        screen_extent_ = {};
        format_ = VK_FORMAT_UNDEFINED;
        srgb_ = false;
        drawn_ = false;
        shown_ = false;
        last_serial_ = 0;
        last_layout_serial_ = 0;
        loaded_layout_serial_ = 0;
        last_edit_ = false;
        overlay_layout_ = VK_IMAGE_LAYOUT_UNDEFINED;
    }

private:
    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        void* data = nullptr;
    };
    struct Framebuffer {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
    };

    bool fail(const char* what) {
        if (!logged_) {
            logged_ = true;
            NVN_LOG("controles táctiles: %s; se desactivan\n", what);
        }
        failed_ = true;
        destroy();
        return false;
    }

    void destroy() {
        VkContext* c = vk();
        if (!c || !c->device) return;
        for (const Framebuffer& f : framebuffers_) {
            if (f.framebuffer) vkDestroyFramebuffer(c->device, f.framebuffer, nullptr);
            if (f.view) vkDestroyImageView(c->device, f.view, nullptr);
        }
        framebuffers_.clear();
        if (pipeline_) vkDestroyPipeline(c->device, pipeline_, nullptr);
        if (pipeline_layout_) vkDestroyPipelineLayout(c->device, pipeline_layout_, nullptr);
        if (render_pass_) vkDestroyRenderPass(c->device, render_pass_, nullptr);
        if (desc_pool_) vkDestroyDescriptorPool(c->device, desc_pool_, nullptr);
        desc_pool_ = VK_NULL_HANDLE;
        desc_set_ = VK_NULL_HANDLE;
        if (set_layout_) vkDestroyDescriptorSetLayout(c->device, set_layout_, nullptr);
        if (sampler_) vkDestroySampler(c->device, sampler_, nullptr);
        if (overlay_view_) vkDestroyImageView(c->device, overlay_view_, nullptr);
        if (overlay_) vkDestroyImage(c->device, overlay_, nullptr);
        if (overlay_mem_) vkFreeMemory(c->device, overlay_mem_, nullptr);
        for (Buffer& b : staging_) {
            if (b.data) vkUnmapMemory(c->device, b.memory);
            if (b.buffer) vkDestroyBuffer(c->device, b.buffer, nullptr);
            if (b.memory) vkFreeMemory(c->device, b.memory, nullptr);
            b = {};
        }
        pipeline_ = VK_NULL_HANDLE;
        pipeline_layout_ = VK_NULL_HANDLE;
        render_pass_ = VK_NULL_HANDLE;
        set_layout_ = VK_NULL_HANDLE;
        sampler_ = VK_NULL_HANDLE;
        overlay_view_ = VK_NULL_HANDLE;
        overlay_ = VK_NULL_HANDLE;
        overlay_mem_ = VK_NULL_HANDLE;
        overlay_w_ = overlay_h_ = 0;
        std::vector<uint8_t>().swap(cpu_);
        overlay_layout_ = VK_IMAGE_LAYOUT_UNDEFINED;
        drawn_ = false;
    }

    bool ensure_target(VkImage image, VkExtent2D extent, VkFormat format) {
        if (extent.width == 0 || extent.height == 0) return false;
        if (format != format_ || extent.width != screen_extent_.width || extent.height != screen_extent_.height) {
            reset();
            screen_extent_ = extent;
            format_ = format;
            srgb_ = is_srgb(format);
            if (!create_pipeline()) return false;
            if (!create_overlay()) return false;
        }
        return framebuffer_for(image, extent);
    }

    bool create_pipeline() {
        VkContext* c = vk();
        VkDescriptorSetLayoutBinding binding{};
        binding.binding = 0;
        binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        binding.descriptorCount = 1;
        binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo sli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sli.bindingCount = 1;
        sli.pBindings = &binding;
        if (vkCreateDescriptorSetLayout(c->device, &sli, nullptr, &set_layout_) != VK_SUCCESS)
            return fail("no pudo crear el descriptor set layout");

        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &set_layout_;
        if (vkCreatePipelineLayout(c->device, &pli, nullptr, &pipeline_layout_) != VK_SUCCESS)
            return fail("no pudo crear el pipeline layout");

        VkAttachmentDescription attachment{};
        attachment.format = format_;
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachment.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        VkAttachmentReference color_ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &color_ref;
        VkSubpassDependency deps[2]{};
        deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
        deps[0].dstSubpass = 0;
        deps[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        deps[1].srcSubpass = 0;
        deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
        deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        deps[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
        deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        deps[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rpi.attachmentCount = 1;
        rpi.pAttachments = &attachment;
        rpi.subpassCount = 1;
        rpi.pSubpasses = &subpass;
        rpi.dependencyCount = 2;
        rpi.pDependencies = deps;
        if (vkCreateRenderPass(c->device, &rpi, nullptr, &render_pass_) != VK_SUCCESS)
            return fail("no pudo crear el render pass");

        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = VK_FILTER_LINEAR;
        si.minFilter = VK_FILTER_LINEAR;
        si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        si.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.maxLod = 0.0f;
        if (vkCreateSampler(c->device, &si, nullptr, &sampler_) != VK_SUCCESS) return fail("no pudo crear el sampler");

        VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
        VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = 1;
        dpi.poolSizeCount = 1;
        dpi.pPoolSizes = &pool_size;
        if (vkCreateDescriptorPool(c->device, &dpi, nullptr, &desc_pool_) != VK_SUCCESS)
            return fail("no pudo crear el descriptor pool");
        VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        dai.descriptorPool = desc_pool_;
        dai.descriptorSetCount = 1;
        dai.pSetLayouts = &set_layout_;
        if (vkAllocateDescriptorSets(c->device, &dai, &desc_set_) != VK_SUCCESS)
            return fail("no pudo crear el descriptor set");

        VkShaderModule vert = VK_NULL_HANDLE, frag = VK_NULL_HANDLE;
        VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        sm.codeSize = sizeof(kTouchVertSpv);
        sm.pCode = kTouchVertSpv;
        if (vkCreateShaderModule(c->device, &sm, nullptr, &vert) != VK_SUCCESS) return fail("no pudo crear el shader vertex");
        sm.codeSize = sizeof(kTouchFragSpv);
        sm.pCode = kTouchFragSpv;
        if (vkCreateShaderModule(c->device, &sm, nullptr, &frag) != VK_SUCCESS) {
            vkDestroyShaderModule(c->device, vert, nullptr);
            return fail("no pudo crear el shader fragment");
        }

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vert;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = frag;
        stages[1].pName = "main";

        VkPipelineVertexInputStateCreateInfo vertex_input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo input_assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        input_assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport_state{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport_state.viewportCount = 1;
        viewport_state.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        raster.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState blend_attachment{};
        blend_attachment.blendEnable = VK_TRUE;
        blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend_attachment.colorBlendOp = VK_BLEND_OP_ADD;
        blend_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend_attachment.alphaBlendOp = VK_BLEND_OP_ADD;
        blend_attachment.colorWriteMask =
            VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = 1;
        blend.pAttachments = &blend_attachment;
        const VkDynamicState dynamics[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = dynamics;

        VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gp.stageCount = 2;
        gp.pStages = stages;
        gp.pVertexInputState = &vertex_input;
        gp.pInputAssemblyState = &input_assembly;
        gp.pViewportState = &viewport_state;
        gp.pRasterizationState = &raster;
        gp.pMultisampleState = &multisample;
        gp.pColorBlendState = &blend;
        gp.pDynamicState = &dynamic;
        gp.layout = pipeline_layout_;
        gp.renderPass = render_pass_;
        gp.subpass = 0;
        const VkResult result = vkCreateGraphicsPipelines(c->device, VK_NULL_HANDLE, 1, &gp, nullptr, &pipeline_);
        vkDestroyShaderModule(c->device, vert, nullptr);
        vkDestroyShaderModule(c->device, frag, nullptr);
        if (result != VK_SUCCESS) return fail("no pudo crear el pipeline");
        return true;
    }

    bool create_overlay() {
        VkContext* c = vk();
        overlay_w_ = std::max(1u, screen_extent_.width / 2);
        overlay_h_ = std::max(1u, screen_extent_.height / 2);
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = VK_FORMAT_R8G8B8A8_UNORM;
        ici.extent = {overlay_w_, overlay_h_, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(c->device, &ici, nullptr, &overlay_) != VK_SUCCESS) return fail("no pudo crear la imagen");

        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(c->device, overlay_, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = find_memory(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(c->device, &ai, nullptr, &overlay_mem_) != VK_SUCCESS ||
            vkBindImageMemory(c->device, overlay_, overlay_mem_, 0) != VK_SUCCESS)
            return fail("no pudo reservar la imagen");

        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = overlay_;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = VK_FORMAT_R8G8B8A8_UNORM;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vkCreateImageView(c->device, &vi, nullptr, &overlay_view_) != VK_SUCCESS) return fail("no pudo crear la vista");

        const VkDeviceSize bytes = VkDeviceSize{overlay_w_} * overlay_h_ * 4;
        for (Buffer& b : staging_) {
            VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bi.size = bytes;
            bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            if (vkCreateBuffer(c->device, &bi, nullptr, &b.buffer) != VK_SUCCESS) return fail("no pudo crear el staging");
            VkMemoryRequirements br;
            vkGetBufferMemoryRequirements(c->device, b.buffer, &br);
            VkMemoryAllocateInfo bai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            bai.allocationSize = br.size;
            bai.memoryTypeIndex = find_memory(br.memoryTypeBits,
                                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            if (bai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(c->device, &bai, nullptr, &b.memory) != VK_SUCCESS ||
                vkBindBufferMemory(c->device, b.buffer, b.memory, 0) != VK_SUCCESS ||
                vkMapMemory(c->device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.data) != VK_SUCCESS)
                return fail("no pudo mapear el staging");
        }
        cpu_.assign(static_cast<size_t>(bytes), 0);

        VkDescriptorImageInfo image_info{sampler_, overlay_view_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = desc_set_;
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &image_info;
        vkUpdateDescriptorSets(c->device, 1, &write, 0, nullptr);
        overlay_layout_ = VK_IMAGE_LAYOUT_UNDEFINED;
        drawn_ = false;
        return true;
    }

    bool framebuffer_for(VkImage image, VkExtent2D extent) {
        for (const Framebuffer& f : framebuffers_)
            if (f.image == image) return true;
        VkContext* c = vk();
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = format_;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView view = VK_NULL_HANDLE;
        if (vkCreateImageView(c->device, &vi, nullptr, &view) != VK_SUCCESS) return fail("no pudo crear la vista del swapchain");
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.renderPass = render_pass_;
        fi.attachmentCount = 1;
        fi.pAttachments = &view;
        fi.width = extent.width;
        fi.height = extent.height;
        fi.layers = 1;
        VkFramebuffer fb = VK_NULL_HANDLE;
        if (vkCreateFramebuffer(c->device, &fi, nullptr, &fb) != VK_SUCCESS) {
            vkDestroyImageView(c->device, view, nullptr);
            return fail("no pudo crear el framebuffer");
        }
        framebuffers_.push_back({image, view, fb});
        return true;
    }

    void refresh_config(NnsdkInput& in) {
        const uint32_t serial = in.touch_layout_serial.load(std::memory_order_acquire);
        if (serial == loaded_layout_serial_) return;
        // Seqlock: el loader escribe los 17 controles y sube touch_layout_shared_serial. Esto evita tocar la SD en cada
        // MOVE del editor (la causa de que arrastrar y escalar fuera pesado).
        LayoutConfig next;
        for (int attempt = 0; attempt < 8; attempt++) {
            const uint32_t before = in.touch_layout_shared_serial.load(std::memory_order_acquire);
            if (before & 1u) continue;
            next.global_alpha = in.touch_global_alpha.load(std::memory_order_relaxed);
            for (int i = 0; i < kCount; i++) {
                next.e[i].x = in.touch_layout_slots[i].x.load(std::memory_order_relaxed);
                next.e[i].y = in.touch_layout_slots[i].y.load(std::memory_order_relaxed);
                next.e[i].scale = in.touch_layout_slots[i].scale.load(std::memory_order_relaxed);
                next.e[i].alpha = in.touch_layout_slots[i].alpha.load(std::memory_order_relaxed);
            }
            const uint32_t after = in.touch_layout_shared_serial.load(std::memory_order_acquire);
            if (before == after) {
                config_ = next;
                break;
            }
        }
        loaded_layout_serial_ = serial;
    }

    void draw_cpu(NnsdkInput& in, VkExtent2D extent) {
        refresh_config(in);
        std::fill(cpu_.begin(), cpu_.end(), 0);
        const float sx = static_cast<float>(overlay_w_) / extent.width;
        const float sy = static_cast<float>(overlay_h_) / extent.height;
        const float s = std::min(sx, sy);
        const Layout l = make_layout(static_cast<float>(extent.width), static_cast<float>(extent.height), &config_);
        Canvas cv(cpu_.data(), static_cast<int>(overlay_w_), static_cast<int>(overlay_h_), srgb_);
        const auto X = [&](float v) { return v * sx; };
        const auto Y = [&](float v) { return v * sy; };
        const auto R = [&](float v) { return v * s; };
        const int font = std::max(2, static_cast<int>(std::lround(3.0f * s)));
        const auto opacity = [&](int id) { return control_alpha(config_, id); };

        const uint64_t buttons = in.touch_buttons.load(std::memory_order_relaxed);
        const int32_t lx = in.touch_sticks[0].load(std::memory_order_relaxed);
        const int32_t ly = in.touch_sticks[1].load(std::memory_order_relaxed);
        const int32_t rx = in.touch_sticks[2].load(std::memory_order_relaxed);
        const int32_t ry = in.touch_sticks[3].load(std::memory_order_relaxed);

        const auto stick = [&](const Circle& c, int32_t vx, int32_t vy, int id) {
            cv.set_alpha(opacity(id));
            const float cx = X(c.x), cy = Y(c.y), r = R(c.r);
            const bool active = std::abs(vx) + std::abs(vy) > 4000;
            cv.circle(cx, cy, r + std::max(2.0f, r * 0.10f), kOutline);
            cv.circle(cx, cy, r, kStickBase);
            cv.ring(cx, cy, r, std::max(2.0f, r * 0.055f), kStickEdge);
            const float kr = r * 0.42f;
            const float travel = std::max(0.0f, r - kr - R(5.0f));
            const float nx = std::clamp(vx / 32767.0f, -1.0f, 1.0f);
            const float ny = std::clamp(-vy / 32767.0f, -1.0f, 1.0f);
            const float kx = cx + nx * travel, ky = cy + ny * travel;
            cv.circle(kx, ky, kr, active ? kKnobActive : kKnob);
            cv.ring(kx, ky, kr, std::max(2.0f, kr * 0.08f), active ? kKnobEdgeActive : kKnobEdge);
            cv.set_alpha(1.0f);
        };
        stick(l.left_stick, lx, ly, kLeftStick);
        stick(l.right_stick, rx, ry, kRightStick);

        const int face_ids[4] = {kFaceA, kFaceB, kFaceX, kFaceY};
        const char* face_labels[4] = {"A", "B", "X", "Y"};
        for (int i = 0; i < 4; i++) {
            cv.set_alpha(opacity(face_ids[i]));
            const Circle& c = l.face[i];
            const float cx = X(c.x), cy = Y(c.y), r = R(c.r);
            const bool pressed = (buttons & npad_bit(face_ids[i])) != 0;
            cv.circle(cx, cy, r + std::max(2.0f, r * 0.10f), kOutline);
            cv.circle(cx, cy, r, pressed ? kFace[i] : kButtonFill);
            cv.ring(cx, cy, r, std::max(2.0f, r * 0.10f), pressed ? kButtonPressedEdge : kFace[i]);
            cv.text_center(cx, cy, font, face_labels[i], pressed ? kTextDark : kText);
        }
        cv.set_alpha(1.0f);

        const int dpad_ids[4] = {kDpadUp, kDpadDown, kDpadLeft, kDpadRight};
        const char* dpad_labels[4] = {"^", "v", "<", ">"};
        for (int i = 0; i < 4; i++) {
            cv.set_alpha(opacity(dpad_ids[i]));
            const Circle& c = l.dpad[i];
            const float cx = X(c.x), cy = Y(c.y), r = R(c.r);
            const bool pressed = (buttons & npad_bit(dpad_ids[i])) != 0;
            cv.circle(cx, cy, r + std::max(2.0f, r * 0.10f), kOutline);
            cv.circle(cx, cy, r, pressed ? kButtonPressed : kButtonFill);
            cv.ring(cx, cy, r, std::max(2.0f, r * 0.10f), pressed ? kButtonPressedEdge : kButtonEdge);
            cv.text_center(cx, cy, font, dpad_labels[i], pressed ? kTextDark : kText);
        }
        cv.set_alpha(1.0f);

        const auto shoulder = [&](const Rect& r, const char* label, int id) {
            cv.set_alpha(opacity(id));
            const float x = X(r.x), y = Y(r.y), w = X(r.w), h = Y(r.h);
            const bool pressed = (buttons & npad_bit(id)) != 0;
            cv.round_rect_border(x, y, w, h, h * 0.32f, std::max(2.0f, h * 0.075f),
                                 pressed ? kButtonPressedEdge : kButtonEdge, pressed ? kButtonPressed : kButtonFill);
            cv.text_center(x + w * 0.5f, y + h * 0.5f, font, label, kText);
            cv.set_alpha(1.0f);
        };
        shoulder(l.l, "L", kShoulderL);
        shoulder(l.zl, "ZL", kShoulderZL);
        shoulder(l.r, "R", kShoulderR);
        shoulder(l.zr, "ZR", kShoulderZR);
        shoulder(l.minus, "-", kMinus);
        shoulder(l.plus, "+", kPlus);

        cv.set_alpha(opacity(kMenu));
        const Circle& mc = l.menu;
        const float mx = X(mc.x), my = Y(mc.y), mr = R(mc.r);
        cv.circle(mx, my, mr + std::max(2.0f, mr * 0.10f), kOutline);
        cv.circle(mx, my, mr, kButtonFill);
        cv.ring(mx, my, mr, std::max(2.0f, mr * 0.10f), kButtonEdge);
        cv.text_center(mx, my, font + 1, "M", kText);
        cv.set_alpha(1.0f);

        // En el editor, un marco amarillo alrededor de A/B/X/Y y de la cruceta: deja claro que se mueven juntos. El
        // grupo elegido para A-/A+ se marca en verde y muestra su opacidad, para que no haya que adivinar qué cambia.
        if (in.touch_layout_edit.load(std::memory_order_acquire)) {
            for (const int group : {kGroupFace, kGroupDpad}) {
                const Rect r = group_bounds(l, group, 12.0f);
                cv.round_rect_outline(X(r.x), Y(r.y), X(r.w), Y(r.h), R(14.0f), std::max(2.0f, R(2.5f)), kGroupEdge);
            }
            const int selected = in.touch_selected_group.load(std::memory_order_relaxed);
            if (selected != kGroupNone) {
                const Rect r = group_bounds(l, selected, 16.0f);
                cv.round_rect_outline(X(r.x), Y(r.y), X(r.w), Y(r.h), R(16.0f), std::max(2.0f, R(3.0f)), kSavedEdge);
                int ids[4];
                const int n = group_controls(selected, ids);
                const float a = n ? control_alpha(config_, ids[0]) : 1.0f;
                char pct[8];
                snprintf(pct, sizeof pct, "%d%%", static_cast<int>(std::lround(a * 100.0f)));
                cv.text(X(r.x), std::max(2.0f, Y(r.y) - 7.0f * font - 2.0f), font, pct, kSavedEdge);
            }
        }
        // Barra del editor: opacidad del control elegido, guardar, restablecer y salir.
        if (in.touch_layout_edit.load(std::memory_order_acquire)) {
            const EditorButtons eb = editor_buttons(extent.width, extent.height);
            const float border = std::max(2.0f, R(2.5f));
            const auto button = [&](const Rect& r, const char* label, Color edge) {
                const float x = X(r.x), y = Y(r.y), w = X(r.w), h = Y(r.h);
                cv.round_rect_border(x, y, w, h, std::max(6.0f, R(12.0f)), border, edge, kButtonFill);
                // RESET ocupa 5 letras: en pantallas pequeñas baja un punto la escala para no salirse del botón.
                const int label_scale = std::max(1, std::min(font + 1, static_cast<int>((w - 8.0f) / 29.0f)));
                cv.text_center(x + w * 0.5f, y + h * 0.5f, label_scale, label, kText);
            };
            const int32_t save_result = in.touch_layout_save_result.load(std::memory_order_relaxed);
            button(eb.alpha_less, "A-", kGroupEdge);
            button(eb.alpha_more, "A+", kSavedEdge);
            button(eb.save, save_result > 0 ? "SAVED" : save_result < 0 ? "ERROR" : "SAVE",
                   save_result > 0 ? kSavedEdge : save_result < 0 ? kResetEdge : kButtonEdge);
            button(eb.reset, "RESET", kResetEdge);
            button(eb.exit, "EXIT", kExitEdge);
        }
    }

    void upload(VkCommandBuffer cmd) {
        const VkDeviceSize bytes = VkDeviceSize{overlay_w_} * overlay_h_ * 4;
        Buffer& b = staging_[staging_next_];
        staging_next_ = (staging_next_ + 1) % kStaging;
        std::memcpy(b.data, cpu_.data(), static_cast<size_t>(bytes));
        const bool first = overlay_layout_ == VK_IMAGE_LAYOUT_UNDEFINED;
        image_barrier(cmd, overlay_, overlay_layout_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      first ? 0 : VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                      first ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {overlay_w_, overlay_h_, 1};
        vkCmdCopyBufferToImage(cmd, b.buffer, overlay_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        image_barrier(cmd, overlay_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        overlay_layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }

    void render(VkCommandBuffer cmd, VkImage image, VkExtent2D extent, bool edit, const NnsdkInput& in) {
        Framebuffer* fb = nullptr;
        for (Framebuffer& f : framebuffers_)
            if (f.image == image) {
                fb = &f;
                break;
            }
        if (!fb) return;
        image_barrier(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                      VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

        VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rp.renderPass = render_pass_;
        rp.framebuffer = fb->framebuffer;
        rp.renderArea = {{0, 0}, extent};
        vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 0, 1, &desc_set_, 0, nullptr);
        VkViewport viewport{0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f, 1.0f};
        vkCmdSetViewport(cmd, 0, 1, &viewport);

        const Layout l = make_layout(static_cast<float>(extent.width), static_cast<float>(extent.height), &config_);
        VkRect2D scissors[kMaxScissor];
        int count = 0;
        const auto add_rect = [&](Rect r) {
            if (count >= kMaxScissor) return;
            const int32_t x0 = std::max(0, static_cast<int32_t>(std::floor(r.x)));
            const int32_t y0 = std::max(0, static_cast<int32_t>(std::floor(r.y)));
            const int32_t x1 = std::min(static_cast<int32_t>(extent.width), static_cast<int32_t>(std::ceil(r.x + r.w)));
            const int32_t y1 = std::min(static_cast<int32_t>(extent.height), static_cast<int32_t>(std::ceil(r.y + r.h)));
            if (x1 <= x0 || y1 <= y0) return;
            scissors[count++] = {{x0, y0}, {static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0)}};
        };
        const auto add = [&](int control) { add_rect(bounds(l, control)); };
        add(kLeftStick);
        add(kRightStick);
        for (int i = 0; i < 4; i++) add(kFaceA + i);
        for (int i = 0; i < 4; i++) add(kDpadUp + i);
        add(kShoulderL);
        add(kShoulderZL);
        add(kShoulderR);
        add(kShoulderZR);
        add(kMinus);
        add(kPlus);
        add(kMenu);
        if (edit) {  // los marcos de grupo y la barra del editor también necesitan su scissor
            add_rect(group_bounds(l, kGroupFace, 16.0f));
            add_rect(group_bounds(l, kGroupDpad, 16.0f));
            const int selected = in.touch_selected_group.load(std::memory_order_acquire);
            if (selected != kGroupNone) {
                const Rect r = group_bounds(l, selected, 20.0f);
                add_rect(r);
                add_rect({r.x, std::max(0.0f, r.y - 52.0f), r.w, 52.0f});  // el texto con el % de opacidad
            }
            const EditorButtons eb = editor_buttons(static_cast<float>(extent.width), static_cast<float>(extent.height));
            add_rect(eb.alpha_less);
            add_rect(eb.alpha_more);
            add_rect(eb.save);
            add_rect(eb.reset);
            add_rect(eb.exit);
        }
        for (int i = 0; i < count; i++) {
            vkCmdSetScissor(cmd, 0, 1, &scissors[i]);
            vkCmdDraw(cmd, 3, 1, 0, 0);
        }
        vkCmdEndRenderPass(cmd);
    }

    bool failed_ = false, logged_ = false;
    bool drawn_ = false, shown_ = false, srgb_ = false;
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    VkExtent2D screen_extent_{};
    uint32_t overlay_w_ = 0, overlay_h_ = 0;
    uint32_t last_serial_ = 0;
    uint32_t last_layout_serial_ = 0, loaded_layout_serial_ = 0;
    bool last_edit_ = false;
    LayoutConfig config_;
    VkImageLayout overlay_layout_ = VK_IMAGE_LAYOUT_UNDEFINED;
    VkRenderPass render_pass_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
    VkDescriptorSet desc_set_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkImage overlay_ = VK_NULL_HANDLE;
    VkDeviceMemory overlay_mem_ = VK_NULL_HANDLE;
    VkImageView overlay_view_ = VK_NULL_HANDLE;
    Buffer staging_[kStaging];
    int staging_next_ = 0;
    std::vector<uint8_t> cpu_;
    std::vector<Framebuffer> framebuffers_;
};

Overlay g_overlay;

}  // namespace

void record(VkCommandBuffer cmd, VkImage image, VkExtent2D extent, VkFormat format) {
    g_overlay.record(cmd, image, extent, format);
}

void reset() { g_overlay.reset(); }

}  // namespace nvn::touch
