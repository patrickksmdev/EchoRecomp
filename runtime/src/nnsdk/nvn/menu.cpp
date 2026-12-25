#include "nnsdk/nvn/menu.h"

#include <SDL2/SDL.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_vulkan.h"
#include "nnsdk/nvn/commands.h"
#include "nnsdk/nvn/flags.h"
#include "nnsdk/nvn/nvn.h"
#include "nnsdk/runtime.h"

extern "C" {
extern char** g_launch_argv;
SDL_Window* hle_vi_get_window(void);
void hle_vi_toggle_fullscreen(void);
void hle_vi_set_window_size(int width, int height);
const char* echo_fs_mods_dir(void);
int echo_fs_mod_count(void);
const char* echo_fs_mod_name(int index);
bool echo_fs_mod_enabled(int index);
void echo_fs_mod_set_enabled(int index, bool enabled);
void echo_fs_reload_mods(void);
}

namespace {

std::atomic<bool> g_open{false};
std::atomic<bool> g_settings_loaded{false};
std::atomic<float> g_volume{1.0f};
std::atomic<bool> g_mute{false};
std::atomic<int> g_op_mode{1};  // 1 = Docked, 0 = Handheld
std::atomic<bool> g_fullscreen{true};
std::atomic<int> g_win_width{1280};
std::atomic<int> g_win_height{720};
std::atomic<int> g_render_scale{0};  // 0 = Auto (Switch dynamic), 50..250 = forced ScreenPercentage %
std::atomic<float> g_fsr_sharpness{0.25f};  // RCAS attenuation in stops (0.0 = sharpest, 1.0 = softest)
std::atomic<int> g_encounter_rate{100};  // 0..300% (step 25%), 100 = default Switch encounter rate
std::atomic<bool> g_cursor_memory{false};  // bypass FindListFirstIndex gate to remember battle commands
std::atomic<int> g_exp_rate{100};  // 0..300% (step 25%), 100 = default EXP rate
std::atomic<int> g_gil_rate{100};  // 0..300% (step 25%), 100 = default Gil rate
std::atomic<int> g_vision_xp_rate{100};  // 0..300% (step 25%), 100 = default Vision MR Point rate

struct RenderScalePreset {
    const char* label;
    int percent;
};
constexpr RenderScalePreset kRenderScalePresets[] = {
    {"Auto (Switch Dynamic)", 0},
    {"75%", 75},
    {"100% (Native 1080p / 720p)", 100},
    {"125%", 125},
    {"133% (1440p target)", 133},
    {"150%", 150},
    {"200% (4K target)", 200},
};
constexpr int kNumRenderScalePresets = static_cast<int>(sizeof(kRenderScalePresets) / sizeof(kRenderScalePresets[0]));

struct ResolutionPreset {
    const char* label;
    int width;
    int height;
};
constexpr ResolutionPreset kResolutionPresets[] = {
    {"1280 x 720 (HD)", 1280, 720},
    {"1920 x 1080 (Full HD)", 1920, 1080},
    {"2560 x 1440 (2K QHD)", 2560, 1440},
    {"3840 x 2160 (4K UHD)", 3840, 2160},
};
constexpr int kNumResolutionPresets = static_cast<int>(sizeof(kResolutionPresets) / sizeof(kResolutionPresets[0]));

std::mutex g_settings_mu;
std::mutex g_event_mu;
std::vector<SDL_Event> g_pending_events;

std::mutex g_vk_mu;
bool g_imgui_init = false;
VkFormat g_rp_format = VK_FORMAT_UNDEFINED;
VkRenderPass g_render_pass = VK_NULL_HANDLE;
VkExtent2D g_fb_extent{};
uint32_t g_swapchain_image_count = 0;
float g_last_scale = 0.0f;

struct ImageTarget {
    VkImageView view = VK_NULL_HANDLE;
    VkFramebuffer fb = VK_NULL_HANDLE;
};
std::unordered_map<uint64_t, ImageTarget> g_targets;

std::string data_dir() {
    const char* d = getenv("NIER_DATA");
    return (d && d[0]) ? std::string(d) : std::string(".");
}

std::string ini_path() {
    return data_dir() + "/echo_settings.ini";
}

bool flag_exists(const char* name) {
    std::string p = data_dir() + "/" + name;
    return access(p.c_str(), F_OK) == 0;
}

void set_flag_file(const char* name, bool present) {
    std::string p = data_dir() + "/" + name;
    if (present) {
        FILE* f = fopen(p.c_str(), "wb");
        if (f) fclose(f);
    } else {
        unlink(p.c_str());
    }
}

void load_settings_once() {
    if (g_settings_loaded.load(std::memory_order_acquire)) return;
    std::lock_guard lock(g_settings_mu);
    if (g_settings_loaded.load(std::memory_order_relaxed)) return;

    FILE* f = fopen(ini_path().c_str(), "rb");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            char* eq = strchr(line, '=');
            if (!eq) continue;
            *eq = '\0';
            std::string key(line);
            const char* val = eq + 1;
            if (key == "volume") {
                float v = strtof(val, nullptr);
                g_volume.store(std::clamp(v, 0.0f, 1.0f), std::memory_order_relaxed);
            } else if (key == "mute") {
                g_mute.store(atoi(val) != 0, std::memory_order_relaxed);
            } else if (key == "operation_mode") {
                g_op_mode.store(atoi(val) ? 1 : 0, std::memory_order_relaxed);
            } else if (key == "fullscreen") {
                g_fullscreen.store(atoi(val) != 0, std::memory_order_relaxed);
            } else if (key == "window_width") {
                int w = atoi(val);
                if (w >= 320 && w <= 7680) g_win_width.store(w, std::memory_order_relaxed);
            } else if (key == "window_height") {
                int h = atoi(val);
                if (h >= 240 && h <= 4320) g_win_height.store(h, std::memory_order_relaxed);
            } else if (key == "render_scale") {
                int s = atoi(val);
                if (s == 0 || (s >= 50 && s <= 250)) g_render_scale.store(s, std::memory_order_relaxed);
            } else if (key == "fsr_sharpness") {
                float sh = strtof(val, nullptr);
                g_fsr_sharpness.store(std::clamp(sh, 0.0f, 1.0f), std::memory_order_relaxed);
            } else if (key == "encounter_rate") {
                int r = atoi(val);
                g_encounter_rate.store(std::clamp((r / 25) * 25, 0, 300), std::memory_order_relaxed);
            } else if (key == "cursor_memory") {
                g_cursor_memory.store(atoi(val) != 0, std::memory_order_relaxed);
            } else if (key == "exp_rate") {
                int r = atoi(val);
                g_exp_rate.store(std::clamp((r / 25) * 25, 0, 300), std::memory_order_relaxed);
            } else if (key == "gil_rate") {
                int r = atoi(val);
                g_gil_rate.store(std::clamp((r / 25) * 25, 0, 300), std::memory_order_relaxed);
            } else if (key == "vision_xp_rate") {
                int r = atoi(val);
                g_vision_xp_rate.store(std::clamp((r / 25) * 25, 0, 300), std::memory_order_relaxed);
            }
        }
        fclose(f);
    }
    g_settings_loaded.store(true, std::memory_order_release);
}

void save_settings() {
    std::lock_guard lock(g_settings_mu);
    std::string dir = data_dir();
    mkdir(dir.c_str(), 0755);
    FILE* f = fopen(ini_path().c_str(), "wb");
    if (!f) return;
    fprintf(f, "volume=%.3f\n", g_volume.load(std::memory_order_relaxed));
    fprintf(f, "mute=%d\n", g_mute.load(std::memory_order_relaxed) ? 1 : 0);
    fprintf(f, "operation_mode=%d\n", g_op_mode.load(std::memory_order_relaxed) ? 1 : 0);
    fprintf(f, "fullscreen=%d\n", g_fullscreen.load(std::memory_order_relaxed) ? 1 : 0);
    fprintf(f, "window_width=%d\n", g_win_width.load(std::memory_order_relaxed));
    fprintf(f, "window_height=%d\n", g_win_height.load(std::memory_order_relaxed));
    fprintf(f, "render_scale=%d\n", g_render_scale.load(std::memory_order_relaxed));
    fprintf(f, "fsr_sharpness=%.2f\n", g_fsr_sharpness.load(std::memory_order_relaxed));
    fprintf(f, "encounter_rate=%d\n", g_encounter_rate.load(std::memory_order_relaxed));
    fprintf(f, "cursor_memory=%d\n", g_cursor_memory.load(std::memory_order_relaxed) ? 1 : 0);
    fprintf(f, "exp_rate=%d\n", g_exp_rate.load(std::memory_order_relaxed));
    fprintf(f, "gil_rate=%d\n", g_gil_rate.load(std::memory_order_relaxed));
    fprintf(f, "vision_xp_rate=%d\n", g_vision_xp_rate.load(std::memory_order_relaxed));
    fclose(f);
}

int g_active_tab = 0;  // 0=Video, 1=Audio, 2=Gameplay, 3=Fixes, 4=Mods

void apply_style(float scale) {
    ImGuiStyle& s = ImGui::GetStyle();
    s = ImGuiStyle();
    ImGui::StyleColorsDark(&s);
    s.WindowRounding = 14.0f;
    s.ChildRounding = 10.0f;
    s.FrameRounding = 7.0f;
    s.GrabRounding = 6.0f;
    s.PopupRounding = 8.0f;
    s.TabRounding = 7.0f;
    s.ScrollbarRounding = 8.0f;
    s.WindowBorderSize = 1.0f;
    s.ChildBorderSize = 1.0f;
    s.FrameBorderSize = 0.0f;
    s.WindowPadding = ImVec2(0.0f, 0.0f);
    s.FramePadding = ImVec2(12.0f, 7.0f);
    s.ItemSpacing = ImVec2(10.0f, 8.0f);
    s.ScrollbarSize = 12.0f;

    ImVec4* c = s.Colors;
    const ImVec4 gold(0.95f, 0.76f, 0.34f, 1.00f);
    const ImVec4 gold_dim(0.68f, 0.52f, 0.22f, 1.00f);
    c[ImGuiCol_WindowBg] = ImVec4(0.07f, 0.08f, 0.11f, 0.96f);
    c[ImGuiCol_ChildBg] = ImVec4(0.09f, 0.11f, 0.15f, 0.92f);
    c[ImGuiCol_PopupBg] = ImVec4(0.08f, 0.09f, 0.13f, 0.98f);
    c[ImGuiCol_Border] = ImVec4(0.32f, 0.38f, 0.50f, 0.30f);
    c[ImGuiCol_Text] = ImVec4(0.95f, 0.94f, 0.90f, 1.00f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.58f, 0.62f, 0.70f, 1.00f);
    c[ImGuiCol_FrameBg] = ImVec4(0.13f, 0.16f, 0.22f, 1.00f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.19f, 0.24f, 0.33f, 1.00f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.24f, 0.30f, 0.42f, 1.00f);
    c[ImGuiCol_Button] = ImVec4(0.14f, 0.18f, 0.25f, 0.95f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.22f, 0.28f, 0.40f, 1.00f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.28f, 0.36f, 0.52f, 1.00f);
    c[ImGuiCol_Header] = ImVec4(0.18f, 0.23f, 0.33f, 1.00f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.24f, 0.30f, 0.42f, 1.00f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.29f, 0.36f, 0.50f, 1.00f);
    c[ImGuiCol_CheckMark] = gold;
    c[ImGuiCol_SliderGrab] = gold_dim;
    c[ImGuiCol_SliderGrabActive] = gold;
    c[ImGuiCol_PlotHistogram] = gold;
    c[ImGuiCol_Separator] = ImVec4(0.32f, 0.38f, 0.50f, 0.28f);
    c[ImGuiCol_TitleBg] = ImVec4(0.06f, 0.07f, 0.10f, 1.00f);
    c[ImGuiCol_TitleBgActive] = ImVec4(0.06f, 0.07f, 0.10f, 1.00f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0.05f, 0.06f, 0.09f, 0.55f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.35f, 0.39f, 0.48f, 0.80f);
    c[ImGuiCol_ScrollbarGrabHovered] = gold_dim;
    c[ImGuiCol_ScrollbarGrabActive] = gold;

    s.ScaleAllSizes(scale);
    ImGui::GetIO().FontGlobalScale = scale;
}

void draw_section_label(const char* title, const char* tag = nullptr) {
    ImGui::TextColored(ImVec4(0.95f, 0.76f, 0.34f, 1.00f), "%s", title);
    if (tag && tag[0]) {
        ImGui::SameLine();
        ImGui::TextDisabled("  [%s]", tag);
    }
    ImGui::Separator();
    ImGui::Spacing();
}

void draw_desc(const char* text) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%s", text);
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
}

bool draw_nav_button(const char* label, bool selected, float width, float height) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (selected) {
        dl->AddRectFilled(p, ImVec2(p.x + width, p.y + height), IM_COL32(42, 49, 68, 220), 8.0f);
        dl->AddRectFilled(ImVec2(p.x, p.y + 8.0f), ImVec2(p.x + 4.0f, p.y + height - 8.0f),
                          IM_COL32(242, 194, 87, 255), 2.0f);
    }
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.20f, 0.25f, 0.35f, 0.55f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.26f, 0.32f, 0.45f, 0.75f));
    ImGui::PushStyleColor(ImGuiCol_Text,
                          selected ? ImVec4(0.95f, 0.76f, 0.34f, 1.00f) : ImVec4(0.86f, 0.87f, 0.90f, 1.00f));
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.14f, 0.5f));
    bool clicked = ImGui::Button(label, ImVec2(width, height));
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(4);
    return clicked;
}

void destroy_targets_locked(VkDevice device) {
    for (auto& [k, t] : g_targets) {
        if (t.fb) vkDestroyFramebuffer(device, t.fb, nullptr);
        if (t.view) vkDestroyImageView(device, t.view, nullptr);
    }
    g_targets.clear();
}

bool create_render_pass_locked(VkDevice device, VkFormat format) {
    if (g_render_pass && g_rp_format == format) return true;
    destroy_targets_locked(device);
    if (g_render_pass) {
        vkDestroyRenderPass(device, g_render_pass, nullptr);
        g_render_pass = VK_NULL_HANDLE;
    }

    VkAttachmentDescription att{};
    att.format = format;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;

    VkAttachmentReference color_ref{};
    color_ref.attachment = 0;
    color_ref.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_ref;

    VkSubpassDependency dep{};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL;
    dep.dstSubpass = 0;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.srcAccessMask = 0;
    dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpci.attachmentCount = 1;
    rpci.pAttachments = &att;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &subpass;
    rpci.dependencyCount = 1;
    rpci.pDependencies = &dep;

    if (vkCreateRenderPass(device, &rpci, nullptr, &g_render_pass) != VK_SUCCESS) {
        NVN_LOG("[menu] vkCreateRenderPass failed\n");
        return false;
    }
    g_rp_format = format;
    return true;
}

bool ensure_imgui_locked(nvn::VkContext* c, SDL_Window* win, VkFormat format, uint32_t img_count) {
    if (!create_render_pass_locked(c->device, format)) return false;

    if (g_imgui_init) {
        if (img_count > g_swapchain_image_count && img_count >= 2) {
            ImGui_ImplVulkan_SetMinImageCount(img_count);
            g_swapchain_image_count = img_count;
        }
        return true;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // keep ImGui layout stateless
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;

    if (!ImGui_ImplSDL2_InitForVulkan(win)) {
        NVN_LOG("[menu] ImGui_ImplSDL2_InitForVulkan failed\n");
        ImGui::DestroyContext();
        return false;
    }

    ImGui_ImplVulkan_InitInfo init{};
    init.ApiVersion = VK_API_VERSION_1_1;
    init.Instance = c->instance;
    init.PhysicalDevice = c->gpu;
    init.Device = c->device;
    init.QueueFamily = c->queue_family;
    init.Queue = c->queue;
    init.RenderPass = g_render_pass;
    init.MinImageCount = std::max(img_count, 2u);
    init.ImageCount = std::max(img_count, 2u);
    init.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    init.DescriptorPoolSize = 8;

    {
        std::lock_guard queue_lock(nvn::vk_queue_mutex());
        if (!ImGui_ImplVulkan_Init(&init)) {
            NVN_LOG("[menu] ImGui_ImplVulkan_Init failed\n");
            ImGui_ImplSDL2_Shutdown();
            ImGui::DestroyContext();
            return false;
        }
    }

    g_swapchain_image_count = init.ImageCount;
    g_imgui_init = true;
    g_last_scale = 0.0f;
    NVN_LOG("[menu] ImGui overlay initialized\n");
    return true;
}

ImageTarget* get_target_locked(VkDevice device, VkImage image, VkExtent2D extent, VkFormat format) {
    if (g_fb_extent.width != extent.width || g_fb_extent.height != extent.height) {
        destroy_targets_locked(device);
        g_fb_extent = extent;
    }
    uint64_t key = reinterpret_cast<uint64_t>(image);
    auto it = g_targets.find(key);
    if (it != g_targets.end()) return &it->second;

    ImageTarget t{};
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = format;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(device, &vci, nullptr, &t.view) != VK_SUCCESS) return nullptr;

    VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fci.renderPass = g_render_pass;
    fci.attachmentCount = 1;
    fci.pAttachments = &t.view;
    fci.width = extent.width;
    fci.height = extent.height;
    fci.layers = 1;
    if (vkCreateFramebuffer(device, &fci, nullptr, &t.fb) != VK_SUCCESS) {
        vkDestroyImageView(device, t.view, nullptr);
        return nullptr;
    }

    auto [ins, _] = g_targets.emplace(key, t);
    return &ins->second;
}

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

void draw_menu_ui(SDL_Window* win, VkExtent2D extent) {
    // Subtle dark scrim over the game frame so the panel stands out cleanly.
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), ImVec2((float)extent.width, (float)extent.height),
                                                  IM_COL32(6, 8, 12, 145));

    const float scale = std::clamp(extent.height / 720.0f, 1.0f, 2.0f);
    const float w = std::clamp(extent.width * 0.60f, 620.0f * scale, 880.0f * scale);
    const float h = std::clamp(extent.height * 0.72f, 440.0f * scale, 620.0f * scale);
    ImGui::SetNextWindowPos(ImVec2(extent.width * 0.5f, extent.height * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);

    bool open = g_open.load(std::memory_order_relaxed);
    if (!ImGui::Begin("##echo_recomp_overlay", &open,
                      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                          ImGuiWindowFlags_NoMove)) {
        ImGui::End();
        if (!open) echo_menu_close();
        return;
    }

    const float sidebar_w = 185.0f * scale;
    const float footer_h = 48.0f * scale;
    const float body_h = h - footer_h;

    // Left navigation rail (LASRecomp style)
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.05f, 0.06f, 0.09f, 0.96f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f * scale, 20.0f * scale));
    ImGui::BeginChild("##sidebar", ImVec2(sidebar_w, body_h), false);
    ImGui::TextColored(ImVec4(0.95f, 0.76f, 0.34f, 1.00f), "ECHO-RECOMP");
    ImGui::TextDisabled("Settings");
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    const char* tabs[] = {"Video", "Audio", "Gameplay", "Fixes", "Mods"};
    const float btn_w = sidebar_w - 32.0f * scale;
    const float btn_h = 40.0f * scale;
    for (int i = 0; i < 5; ++i) {
        if (draw_nav_button(tabs[i], g_active_tab == i, btn_w, btn_h)) {
            g_active_tab = i;
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImGui::SameLine(0.0f, 0.0f);

    // Right content panel
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.07f, 0.08f, 0.11f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f * scale, 20.0f * scale));
    ImGui::BeginChild("##content", ImVec2(w - sidebar_w, body_h), false);

    if (g_active_tab == 0) {
        // DISPLAY CARD
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f * scale, 14.0f * scale));
        ImGui::BeginChild("##card_display", ImVec2(0, 0),
                          ImGuiChildFlags_Border | ImGuiChildFlags_AutoResizeY);
        draw_section_label("DISPLAY", "LIVE");

        Uint32 flags = win ? SDL_GetWindowFlags(win) : 0;
        bool is_fs = (flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP)) != 0;
        if (ImGui::Checkbox("Fullscreen Borderless  (F11 / Alt+Enter)", &is_fs)) {
            hle_vi_toggle_fullscreen();
            if (g_open.load(std::memory_order_relaxed)) SDL_ShowCursor(SDL_ENABLE);
        }
        draw_desc("Switches between borderless desktop fullscreen and a resizable window. Saved automatically.");

        int cur_w = g_win_width.load(std::memory_order_relaxed);
        int cur_h = g_win_height.load(std::memory_order_relaxed);
        int cur_idx = -1;
        for (int i = 0; i < kNumResolutionPresets; ++i) {
            if (kResolutionPresets[i].width == cur_w && kResolutionPresets[i].height == cur_h) {
                cur_idx = i;
                break;
            }
        }
        char custom_label[64];
        const char* preview = (cur_idx >= 0) ? kResolutionPresets[cur_idx].label : custom_label;
        if (cur_idx < 0) snprintf(custom_label, sizeof(custom_label), "%d x %d (Custom)", cur_w, cur_h);
        if (ImGui::BeginCombo("Window Resolution", preview)) {
            for (int i = 0; i < kNumResolutionPresets; ++i) {
                bool selected = (i == cur_idx);
                if (ImGui::Selectable(kResolutionPresets[i].label, selected)) {
                    hle_vi_set_window_size(kResolutionPresets[i].width, kResolutionPresets[i].height);
                }
                if (selected) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        char swap_info[128];
        if (is_fs) {
            snprintf(swap_info, sizeof(swap_info),
                     "Active swapchain: %ux%u (fullscreen uses desktop resolution; preset applies in windowed mode).",
                     extent.width, extent.height);
        } else {
            snprintf(swap_info, sizeof(swap_info), "Active swapchain: %ux%u.", extent.width, extent.height);
        }
        draw_desc(swap_info);
        ImGui::EndChild();
        ImGui::PopStyleVar();

        ImGui::Spacing();

        // PERFORMANCE & QUALITY CARD
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f * scale, 14.0f * scale));
        ImGui::BeginChild("##card_quality", ImVec2(0, 0),
                          ImGuiChildFlags_Border | ImGuiChildFlags_AutoResizeY);
        draw_section_label("PERFORMANCE & IMAGE QUALITY");

        bool show_fps = !flag_exists("sin_fps");
        if (ImGui::Checkbox("Show FPS Counter", &show_fps)) {
            set_flag_file("sin_fps", !show_fps);
        }
        draw_desc("Displays the live frame rate overlay on screen. [LIVE]");

        bool unlock_60fps = flag_exists("60fps");
        if (ImGui::Checkbox("Unlock 60 FPS", &unlock_60fps)) {
            set_flag_file("60fps", unlock_60fps);
        }
        draw_desc("Forces NVN present interval 1 to run at 60 FPS instead of the Switch 30 FPS cap. [LIVE]");

        bool fsr_always = flag_exists("fsr_siempre");
        if (ImGui::Checkbox("Force Full FSR 1 (EASU + RCAS)", &fsr_always)) {
            set_flag_file("fsr_siempre", fsr_always);
        }
        draw_desc("Disables automatic mobile-style FSR downgrade so full upscaling stays active on desktop GPUs. [LIVE]");

        float sharp_pct = (1.0f - std::clamp(g_fsr_sharpness.load(std::memory_order_relaxed), 0.0f, 1.0f)) * 100.0f;
        if (ImGui::SliderFloat("FSR Sharpness", &sharp_pct, 0.0f, 100.0f, "%.0f%%")) {
            float stops = std::clamp(1.0f - (sharp_pct / 100.0f), 0.0f, 1.0f);
            g_fsr_sharpness.store(stops, std::memory_order_release);
            save_settings();
        }
        draw_desc("Adjusts AMD RCAS sharpening intensity (default 75%). Higher values look crisper but may add halos. [LIVE]");

        int cur_scale = g_render_scale.load(std::memory_order_relaxed);
        int scale_idx = 0;
        for (int i = 0; i < kNumRenderScalePresets; ++i) {
            if (kRenderScalePresets[i].percent == cur_scale) {
                scale_idx = i;
                break;
            }
        }
        if (ImGui::BeginCombo("Internal Resolution", kRenderScalePresets[scale_idx].label)) {
            for (int i = 0; i < kNumRenderScalePresets; ++i) {
                bool selected = (i == scale_idx);
                if (ImGui::Selectable(kRenderScalePresets[i].label, selected)) {
                    g_render_scale.store(kRenderScalePresets[i].percent, std::memory_order_release);
                    save_settings();
                }
                if (selected) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        draw_desc("Overrides UE5 ScreenPercentage (133% = 2300x1296 supersampling, 200% = 3456x1944). [RESTART]");

        int op_mode = g_op_mode.load(std::memory_order_relaxed);
        const char* modes[] = {"Handheld (720p profile)", "Docked (1080p profile)"};
        if (ImGui::Combo("Console Mode", &op_mode, modes, 2)) {
            g_op_mode.store(op_mode, std::memory_order_release);
            save_settings();
        }
        draw_desc("Selects the Switch operation profile reported to the game. [RESTART]");
        ImGui::EndChild();
        ImGui::PopStyleVar();
    } else if (g_active_tab == 1) {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f * scale, 14.0f * scale));
        ImGui::BeginChild("##card_audio", ImVec2(0, 0),
                          ImGuiChildFlags_Border | ImGuiChildFlags_AutoResizeY);
        draw_section_label("AUDIO OUTPUT", "LIVE");

        float vol_pct = g_volume.load(std::memory_order_relaxed) * 100.0f;
        if (ImGui::SliderFloat("Master Volume", &vol_pct, 0.0f, 100.0f, "%.0f%%")) {
            g_volume.store(std::clamp(vol_pct / 100.0f, 0.0f, 1.0f), std::memory_order_release);
            save_settings();
        }
        draw_desc("Controls the SDL2 stereo downmix output volume in real time.");

        bool mute = g_mute.load(std::memory_order_relaxed);
        if (ImGui::Checkbox("Mute Audio", &mute)) {
            g_mute.store(mute, std::memory_order_release);
            save_settings();
        }
        draw_desc("Silences all game audio immediately without losing your volume level.");
        ImGui::EndChild();
        ImGui::PopStyleVar();
    } else if (g_active_tab == 2) {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f * scale, 14.0f * scale));
        ImGui::BeginChild("##card_gameplay", ImVec2(0, 0),
                          ImGuiChildFlags_Border | ImGuiChildFlags_AutoResizeY);
        draw_section_label("QUALITY OF LIFE", "LIVE");

        int rate = g_encounter_rate.load(std::memory_order_relaxed);
        int step = std::clamp((rate + 12) / 25, 0, 12);
        char rate_fmt[32];
        if (step == 0) {
            snprintf(rate_fmt, sizeof(rate_fmt), "0%% (Off)");
        } else {
            snprintf(rate_fmt, sizeof(rate_fmt), "%d%%", step * 25);
        }
        if (ImGui::SliderInt("Random Encounter Rate", &step, 0, 12, rate_fmt)) {
            g_encounter_rate.store(step * 25, std::memory_order_release);
            save_settings();
        }
        draw_desc("Scales random field encounter accumulation from 0% (disabled) to 300% in 25% steps. Story and boss battles are unaffected.");

        ImGui::Spacing();

        bool cursor_mem = g_cursor_memory.load(std::memory_order_relaxed);
        if (ImGui::Checkbox("Battle Cursor Memory (Experimental)", &cursor_mem)) {
            g_cursor_memory.store(cursor_mem, std::memory_order_release);
            save_settings();
        }
        draw_desc("Unlocks the game's built-in ListIndexMap lookup so battle command menus remember your previously selected skill/command.");

        ImGui::Spacing();

        int exp_rate = g_exp_rate.load(std::memory_order_relaxed);
        int exp_step = std::clamp((exp_rate + 12) / 25, 0, 12);
        char exp_fmt[32];
        snprintf(exp_fmt, sizeof(exp_fmt), exp_step == 0 ? "0%% (Off)" : "%d%%", exp_step * 25);
        if (ImGui::SliderInt("EXP Rate", &exp_step, 0, 12, exp_fmt)) {
            g_exp_rate.store(exp_step * 25, std::memory_order_release);
            save_settings();
        }
        draw_desc("Multiplies battle EXP gained on top of the current difficulty setting (0% to 300% in 25% steps).");

        int gil_rate = g_gil_rate.load(std::memory_order_relaxed);
        int gil_step = std::clamp((gil_rate + 12) / 25, 0, 12);
        char gil_fmt[32];
        snprintf(gil_fmt, sizeof(gil_fmt), gil_step == 0 ? "0%% (Off)" : "%d%%", gil_step * 25);
        if (ImGui::SliderInt("Gil Rate", &gil_step, 0, 12, gil_fmt)) {
            g_gil_rate.store(gil_step * 25, std::memory_order_release);
            save_settings();
        }
        draw_desc("Multiplies battle Gil gained on top of the current difficulty setting (0% to 300% in 25% steps).");

        int vxp_rate = g_vision_xp_rate.load(std::memory_order_relaxed);
        int vxp_step = std::clamp((vxp_rate + 12) / 25, 0, 12);
        char vxp_fmt[32];
        snprintf(vxp_fmt, sizeof(vxp_fmt), vxp_step == 0 ? "0%% (Off)" : "%d%%", vxp_step * 25);
        if (ImGui::SliderInt("Vision XP Rate", &vxp_step, 0, 12, vxp_fmt)) {
            g_vision_xp_rate.store(vxp_step * 25, std::memory_order_release);
            save_settings();
        }
        draw_desc("Multiplies Vision Synchro / MR Point EXP gained on top of the current difficulty setting (0% to 300% in 25% steps).");
        ImGui::EndChild();
        ImGui::PopStyleVar();
    } else if (g_active_tab == 3) {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f * scale, 14.0f * scale));
        ImGui::BeginChild("##card_fixes", ImVec2(0, 0),
                          ImGuiChildFlags_Border | ImGuiChildFlags_AutoResizeY);
        draw_section_label("GRAPHICS COMPATIBILITY FIXES", "RESTART");

        bool fragdepth_fix = !flag_exists("sin_bias_fragdepth");
        if (ImGui::Checkbox("FragDepth Prepass Match Fix", &fragdepth_fix)) {
            set_flag_file("sin_bias_fragdepth", !fragdepth_fix);
        }
        draw_desc("Fixes black horizontal stripes and flickering on characters, guards, and Bahamut by simplifying (pdo*w)*(1/w)->pdo in DepthReplacing shaders so EQUAL depth matches bit-exactly.");

        bool fire_lod_fix = !flag_exists("sin_fix_fuego_lod");
        if (ImGui::Checkbox("Fire Explicit LOD 0.0 Fix", &fire_lod_fix)) {
            set_flag_file("sin_fix_fuego_lod", !fire_lod_fix);
        }
        draw_desc("Replaces implicit LOD sampling on fire shaders with explicit LOD 0.0 to eliminate blocky maze-like cracks. Applies on shader compile.");
        ImGui::EndChild();
        ImGui::PopStyleVar();
    } else if (g_active_tab == 4) {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f * scale, 14.0f * scale));
        ImGui::BeginChild("##card_mods", ImVec2(0, 0),
                          ImGuiChildFlags_Border | ImGuiChildFlags_AutoResizeY);
        draw_section_label("LAYEREDFS MODS", "RESTART");

        ImGui::TextDisabled("Folder: %s", echo_fs_mods_dir());
        ImGui::SameLine();
        if (ImGui::SmallButton("Refresh")) {
            echo_fs_reload_mods();
        }
        ImGui::Spacing();
        const int count = echo_fs_mod_count();
        if (count == 0) {
            draw_desc("No mods found. Place each mod in its own folder as <mod_name>/romfs/<path> or <mod_name>/<path>.");
        } else {
            for (int i = 0; i < count; i++) {
                bool en = echo_fs_mod_enabled(i);
                char label[300];
                snprintf(label, sizeof label, "%s##mod_%d", echo_fs_mod_name(i), i);
                if (ImGui::Checkbox(label, &en)) {
                    echo_fs_mod_set_enabled(i, en);
                }
            }
            ImGui::Spacing();
            draw_desc("Mods load in alphabetical order (later mods override earlier ones on file conflicts). Restart the game to apply changes.");
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
    }

    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    // Footer bar
    ImGui::Separator();
    ImGui::SetCursorPos(ImVec2(20.0f * scale, body_h + 11.0f * scale));
    ImGui::TextDisabled("F1 / Back+Start: Toggle   |   Esc: Close   |   F11: Fullscreen");
    ImGui::SameLine(w - 236.0f * scale);
    ImGui::SetCursorPosY(body_h + 7.0f * scale);
    if (ImGui::Button("Restart", ImVec2(110.0f * scale, 32.0f * scale))) {
        if (g_launch_argv && g_launch_argv[0]) {
            fflush(NULL);
            execv("/proc/self/exe", g_launch_argv);
        }
    }
    ImGui::SameLine(w - 116.0f * scale);
    ImGui::SetCursorPosY(body_h + 7.0f * scale);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.86f, 0.66f, 0.25f, 0.95f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.95f, 0.76f, 0.34f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.78f, 0.58f, 0.20f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.08f, 0.10f, 1.00f));
    if (ImGui::Button("Close", ImVec2(96.0f * scale, 32.0f * scale))) {
        open = false;
    }
    ImGui::PopStyleColor(4);

    ImGui::End();
    if (!open) echo_menu_close();
}

}  // namespace

extern "C" {

bool echo_menu_is_open(void) {
    return g_open.load(std::memory_order_acquire);
}

void echo_menu_toggle(void) {
    load_settings_once();
    bool prev = g_open.load(std::memory_order_relaxed);
    bool next = !prev;
    g_open.store(next, std::memory_order_release);
    if (SDL_Window* win = hle_vi_get_window()) {
        Uint32 flags = SDL_GetWindowFlags(win);
        bool is_fs = (flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP)) != 0;
        if (next) {
            SDL_ShowCursor(SDL_ENABLE);
        } else if (is_fs) {
            SDL_ShowCursor(SDL_DISABLE);
        }
    }
    NVN_LOG("[menu] %s\n", next ? "opened" : "closed");
}

void echo_menu_close(void) {
    if (!g_open.exchange(false, std::memory_order_acq_rel)) return;
    if (SDL_Window* win = hle_vi_get_window()) {
        Uint32 flags = SDL_GetWindowFlags(win);
        bool is_fs = (flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP)) != 0;
        if (is_fs) SDL_ShowCursor(SDL_DISABLE);
    }
    NVN_LOG("[menu] closed\n");
}

void echo_menu_push_event(const void* sdl_event) {
    if (!sdl_event) return;
    std::lock_guard lock(g_event_mu);
    if (g_pending_events.size() < 256) {
        g_pending_events.push_back(*static_cast<const SDL_Event*>(sdl_event));
    }
}

float echo_menu_master_volume(void) {
    load_settings_once();
    if (g_mute.load(std::memory_order_relaxed)) return 0.0f;
    return g_volume.load(std::memory_order_relaxed);
}

int echo_menu_operation_mode(void) {
    load_settings_once();
    return g_op_mode.load(std::memory_order_relaxed);
}

bool echo_menu_fullscreen(void) {
    load_settings_once();
    return g_fullscreen.load(std::memory_order_relaxed);
}

void echo_menu_set_fullscreen(bool fullscreen) {
    load_settings_once();
    g_fullscreen.store(fullscreen, std::memory_order_release);
    save_settings();
}

int echo_menu_window_width(void) {
    load_settings_once();
    return g_win_width.load(std::memory_order_relaxed);
}

int echo_menu_window_height(void) {
    load_settings_once();
    return g_win_height.load(std::memory_order_relaxed);
}

void echo_menu_set_window_size(int width, int height) {
    if (width < 320 || width > 7680 || height < 240 || height > 4320) return;
    load_settings_once();
    g_win_width.store(width, std::memory_order_release);
    g_win_height.store(height, std::memory_order_release);
    save_settings();
}

int echo_menu_render_scale(void) {
    load_settings_once();
    return g_render_scale.load(std::memory_order_relaxed);
}

float echo_menu_fsr_sharpness(void) {
    load_settings_once();
    return g_fsr_sharpness.load(std::memory_order_relaxed);
}

int echo_menu_encounter_rate(void) {
    load_settings_once();
    return g_encounter_rate.load(std::memory_order_relaxed);
}

bool echo_menu_cursor_memory(void) {
    load_settings_once();
    return g_cursor_memory.load(std::memory_order_relaxed);
}

int echo_menu_exp_rate(void) {
    load_settings_once();
    return g_exp_rate.load(std::memory_order_relaxed);
}

int echo_menu_gil_rate(void) {
    load_settings_once();
    return g_gil_rate.load(std::memory_order_relaxed);
}

int echo_menu_vision_xp_rate(void) {
    load_settings_once();
    return g_vision_xp_rate.load(std::memory_order_relaxed);
}

}  // extern "C"

namespace nvn::menu {

void record(VkCommandBuffer cmd, VkImage image, VkExtent2D extent, VkFormat format) {
    if (!g_open.load(std::memory_order_acquire)) {
        // Keep queue empty while closed
        std::lock_guard lock(g_event_mu);
        g_pending_events.clear();
        return;
    }

    load_settings_once();
    VkContext* c = vk();
    SDL_Window* win = hle_vi_get_window();
    if (!c || !win || !image || extent.width == 0 || extent.height == 0) return;

    std::lock_guard vk_lock(g_vk_mu);
    if (!ensure_imgui_locked(c, win, format, 3)) return;

    ImageTarget* target = get_target_locked(c->device, image, extent, format);
    if (!target) return;

    // Drain queued SDL events on the render thread
    std::vector<SDL_Event> events;
    {
        std::lock_guard lock(g_event_mu);
        events.swap(g_pending_events);
    }
    for (const SDL_Event& ev : events) {
        ImGui_ImplSDL2_ProcessEvent(&ev);
    }

    const float scale = std::clamp(extent.height / 720.0f, 1.0f, 2.5f);
    if (std::fabs(scale - g_last_scale) > 0.05f) {
        apply_style(scale);
        g_last_scale = scale;
    }

    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    ImGui::NewFrame();

    draw_menu_ui(win, extent);

    ImGui::Render();
    ImDrawData* draw_data = ImGui::GetDrawData();
    if (!draw_data || draw_data->CmdListsCount == 0) return;

    image_barrier(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_ACCESS_TRANSFER_WRITE_BIT,
                  VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

    VkRenderPassBeginInfo rpbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rpbi.renderPass = g_render_pass;
    rpbi.framebuffer = target->fb;
    rpbi.renderArea = {{0, 0}, extent};
    vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

    ImGui_ImplVulkan_RenderDrawData(draw_data, cmd);

    vkCmdEndRenderPass(cmd);
}

void reset() {
    std::lock_guard vk_lock(g_vk_mu);
    VkContext* c = vk();
    if (!c) return;
    destroy_targets_locked(c->device);
    g_fb_extent = {};
}

void shutdown() {
    std::lock_guard vk_lock(g_vk_mu);
    VkContext* c = vk();
    if (c) {
        destroy_targets_locked(c->device);
    }
    if (g_imgui_init) {
        if (c) {
            std::lock_guard queue_lock(vk_queue_mutex());
            vkQueueWaitIdle(c->queue);
        }
        ImGui_ImplVulkan_Shutdown();
        ImGui_ImplSDL2_Shutdown();
        ImGui::DestroyContext();
        g_imgui_init = false;
    }
    if (c && g_render_pass) {
        vkDestroyRenderPass(c->device, g_render_pass, nullptr);
        g_render_pass = VK_NULL_HANDLE;
    }
    g_rp_format = VK_FORMAT_UNDEFINED;
    g_fb_extent = {};
}

}  // namespace nvn::menu
