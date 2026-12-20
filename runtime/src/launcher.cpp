#include "launcher.h"
#include "gamelib.h"

#include <SDL2/SDL.h>
#include <SDL2/SDL_vulkan.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_vulkan.h"

namespace {

bool file_ok(const std::string& p) {
    struct stat st{};
    return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool dir_ok(const std::string& p) {
    struct stat st{};
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool validate_game_dir(const std::string& dir, std::string& out_msg) {
    if (!dir_ok(dir)) {
        out_msg = "Directory not found.";
        return false;
    }
    std::string missing;
    if (!file_ok(dir + "/exefs/main")) missing += "exefs/main ";
    if (!file_ok(dir + "/exefs/subsdk0")) missing += "exefs/subsdk0 ";
    if (!dir_ok(dir + "/romfs")) missing += "romfs/ ";
    if (!missing.empty()) {
        out_msg = "Missing: " + missing;
        return false;
    }
    out_msg = "Valid game folder (exefs/main, exefs/subsdk0, romfs/).";
    return true;
}

std::string repo_root_guess() {
    char exe[1024];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        std::string p(exe);
        auto slash = p.rfind('/');
        if (slash != std::string::npos) {
            std::string dir = p.substr(0, slash);
            if (file_ok(dir + "/../CMakeLists.txt")) return dir + "/..";
            if (file_ok(dir + "/CMakeLists.txt")) return dir;
        }
    }
    return ".";
}

std::string pick_directory_dialog(const std::string& current) {
    const char* cmds[] = {
        "zenity --file-selection --directory --title='Select Game Folder (exefs + romfs)' 2>/dev/null",
        "kdialog --getexistingdirectory . 'Select Game Folder (exefs + romfs)' 2>/dev/null",
    };
    (void)current;
    for (const char* cmd : cmds) {
        FILE* fp = popen(cmd, "r");
        if (!fp) continue;
        char buf[1024];
        std::string res;
        if (fgets(buf, sizeof(buf), fp)) {
            res = buf;
            while (!res.empty() && (res.back() == '\n' || res.back() == '\r')) res.pop_back();
        }
        int rc = pclose(fp);
        if (rc == 0 && !res.empty()) return res;
    }
    return "";
}

struct BuildState {
    std::mutex mu;
    std::string log;
    std::atomic<bool> running{false};
    std::atomic<bool> cancel{false};
    std::atomic<int> active_pid{-1};
    std::atomic<float> progress{0.0f};
    std::string status = "Ready";
    bool finished_ok = false;

    void append(const std::string& line) {
        std::lock_guard lock(mu);
        log += line;
        if (log.size() > 128 * 1024) {
            log.erase(0, log.size() - 96 * 1024);
        }
    }

    void set_status(const std::string& s) {
        std::lock_guard lock(mu);
        status = s;
    }

    std::string get_status() {
        std::lock_guard lock(mu);
        return status;
    }
};

int run_shell_stream(const std::string& cmd, BuildState& st) {
    st.append("$ " + cmd + "\n");
    int fds[2];
    if (pipe(fds) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (pid == 0) {
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        close(fds[0]);
        close(fds[1]);
        execl("/bin/bash", "bash", "-c", cmd.c_str(), (char*)nullptr);
        _exit(127);
    }
    close(fds[1]);
    st.active_pid.store(static_cast<int>(pid), std::memory_order_release);
    char buf[512];
    ssize_t n;
    while ((n = read(fds[0], buf, sizeof(buf) - 1)) > 0) {
        buf[n] = '\0';
        st.append(buf);
        if (st.cancel.load(std::memory_order_relaxed)) {
            kill(pid, SIGTERM);
            break;
        }
    }
    close(fds[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    st.active_pid.store(-1, std::memory_order_release);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

void start_build_thread(BuildState& st, const std::string& root, const std::string& game_dir,
                        bool do_gen, bool do_jt, bool do_cmake) {
    st.running.store(true);
    st.cancel.store(false);
    st.progress.store(0.0f);
    st.finished_ok = false;

    std::thread([&st, root, game_dir, do_gen, do_jt, do_cmake]() {
        std::string py = file_ok(root + "/.venv/bin/python") ? (root + "/.venv/bin/python") : "python3";
        std::string gen_dir = root + "/generated";
        std::string build_dir = root + "/build";
        int total = (do_gen ? 1 : 0) + (do_jt ? 1 : 0) + (do_cmake ? 1 : 0);
        if (total == 0) total = 1;
        int done = 0;

        auto check_cancel = [&]() {
            if (st.cancel.load(std::memory_order_relaxed)) {
                st.append("\n[launcher] Build cancelled by user.\n");
                st.set_status("Cancelled");
                return true;
            }
            return false;
        };

        try {
            if (do_gen) {
                st.set_status("Generating C sources (subsdk0)...");
                std::string c1 = "mkdir -p '" + gen_dir + "' && '" + py + "' '" + root + "/tools/gen.py' subsdk0 '" +
                                 game_dir + "/exefs/subsdk0' 0x7100000000 '" + gen_dir + "' --simd c";
                if (run_shell_stream(c1, st) != 0) throw std::runtime_error("gen.py (subsdk0) failed");
                if (check_cancel()) goto out;

                st.set_status("Generating C sources (main)...");
                std::string c2 = "'" + py + "' '" + root + "/tools/gen.py' main '" + game_dir +
                                 "/exefs/main' 0x7101000000 '" + gen_dir + "' --simd c";
                if (run_shell_stream(c2, st) != 0) throw std::runtime_error("gen.py (main) failed");
                if (check_cancel()) goto out;
                st.progress.store(static_cast<float>(++done) / total);
            }

            if (do_jt) {
                st.set_status("Resolving indirect jump tables...");
                std::string c3 = "'" + py + "' '" + root + "/tools/fix_jumptables.py' --gen-dir '" + gen_dir +
                                 "' --nso '" + game_dir + "/exefs/main'";
                if (run_shell_stream(c3, st) != 0) throw std::runtime_error("fix_jumptables.py failed");
                if (check_cancel()) goto out;
                st.progress.store(static_cast<float>(++done) / total);
            }

            if (do_cmake) {
                st.set_status("Configuring & building libecho_game.so...");
                std::string c4 = "cmake -S '" + root + "' -B '" + build_dir +
                                 "' -DCMAKE_BUILD_TYPE=Release && cmake --build '" + build_dir +
                                 "' --target echo_game -j$(nproc)";
                if (run_shell_stream(c4, st) != 0) throw std::runtime_error("CMake build of echo_game failed");
                if (check_cancel()) goto out;
                st.progress.store(static_cast<float>(++done) / total);
            }

            st.finished_ok = true;
            st.append("\n[launcher] Build completed successfully!\n");
            st.set_status("Build succeeded — ready to Play!");
        } catch (const std::exception& e) {
            st.append(std::string("\n[launcher] ERROR: ") + e.what() + "\n");
            st.set_status(std::string("Failed: ") + e.what());
        }
    out:
        st.running.store(false);
    }).detach();
}

// Minimal standalone Vulkan context for the pre-boot launcher window.
struct LauncherVk {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    uint32_t queue_family = 0;
    VkQueue queue = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D extent{960, 620};
    VkRenderPass render_pass = VK_NULL_HANDLE;
    std::vector<VkImage> images;
    std::vector<VkImageView> views;
    std::vector<VkFramebuffer> fbs;
    VkCommandPool cmd_pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkSemaphore sem_acq = VK_NULL_HANDLE;
    VkSemaphore sem_ren = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
};

void destroy_swapchain(LauncherVk& v) {
    for (auto fb : v.fbs) vkDestroyFramebuffer(v.device, fb, nullptr);
    v.fbs.clear();
    for (auto iv : v.views) vkDestroyImageView(v.device, iv, nullptr);
    v.views.clear();
    if (v.swapchain) {
        vkDestroySwapchainKHR(v.device, v.swapchain, nullptr);
        v.swapchain = VK_NULL_HANDLE;
    }
}

bool create_swapchain(LauncherVk& v, SDL_Window* win) {
    VkSurfaceCapabilitiesKHR caps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(v.gpu, v.surface, &caps);
    uint32_t fc = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(v.gpu, v.surface, &fc, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(fc);
    vkGetPhysicalDeviceSurfaceFormatsKHR(v.gpu, v.surface, &fc, fmts.data());
    VkSurfaceFormatKHR chosen = fmts[0];
    for (const auto& f : fmts) {
        if ((f.format == VK_FORMAT_R8G8B8A8_UNORM || f.format == VK_FORMAT_B8G8R8A8_UNORM) &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen = f;
            break;
        }
    }
    v.format = chosen.format;
    int w = 960, h = 620;
    SDL_Vulkan_GetDrawableSize(win, &w, &h);
    v.extent = {
        std::clamp(static_cast<uint32_t>(std::max(w, 1)), caps.minImageExtent.width, caps.maxImageExtent.width),
        std::clamp(static_cast<uint32_t>(std::max(h, 1)), caps.minImageExtent.height, caps.maxImageExtent.height),
    };
    VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sci.surface = v.surface;
    sci.minImageCount = std::max(2u, caps.minImageCount);
    if (caps.maxImageCount > 0 && sci.minImageCount > caps.maxImageCount) sci.minImageCount = caps.maxImageCount;
    sci.imageFormat = chosen.format;
    sci.imageColorSpace = chosen.colorSpace;
    sci.imageExtent = v.extent;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    sci.clipped = VK_TRUE;
    if (vkCreateSwapchainKHR(v.device, &sci, nullptr, &v.swapchain) != VK_SUCCESS) return false;

    uint32_t ic = 0;
    vkGetSwapchainImagesKHR(v.device, v.swapchain, &ic, nullptr);
    v.images.resize(ic);
    vkGetSwapchainImagesKHR(v.device, v.swapchain, &ic, v.images.data());

    if (!v.render_pass) {
        VkAttachmentDescription att{};
        att.format = v.format;
        att.samples = VK_SAMPLE_COUNT_1_BIT;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sp{};
        sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sp.colorAttachmentCount = 1;
        sp.pColorAttachments = &ref;
        VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rpci.attachmentCount = 1;
        rpci.pAttachments = &att;
        rpci.subpassCount = 1;
        rpci.pSubpasses = &sp;
        if (vkCreateRenderPass(v.device, &rpci, nullptr, &v.render_pass) != VK_SUCCESS) return false;
    }

    for (VkImage img : v.images) {
        VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        ivci.image = img;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = v.format;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView iv = VK_NULL_HANDLE;
        if (vkCreateImageView(v.device, &ivci, nullptr, &iv) != VK_SUCCESS) return false;
        v.views.push_back(iv);

        VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fci.renderPass = v.render_pass;
        fci.attachmentCount = 1;
        fci.pAttachments = &iv;
        fci.width = v.extent.width;
        fci.height = v.extent.height;
        fci.layers = 1;
        VkFramebuffer fb = VK_NULL_HANDLE;
        if (vkCreateFramebuffer(v.device, &fci, nullptr, &fb) != VK_SUCCESS) return false;
        v.fbs.push_back(fb);
    }
    return true;
}

bool init_vk(LauncherVk& v, SDL_Window* win) {
    uint32_t ec = 0;
    if (!SDL_Vulkan_GetInstanceExtensions(win, &ec, nullptr)) return false;
    std::vector<const char*> exts(ec);
    SDL_Vulkan_GetInstanceExtensions(win, &ec, exts.data());

    VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    ai.pApplicationName = "echo-recomp launcher";
    ai.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &ai;
    ici.enabledExtensionCount = static_cast<uint32_t>(exts.size());
    ici.ppEnabledExtensionNames = exts.data();
    if (vkCreateInstance(&ici, nullptr, &v.instance) != VK_SUCCESS) return false;
    if (!SDL_Vulkan_CreateSurface(win, v.instance, &v.surface)) return false;

    uint32_t gc = 0;
    vkEnumeratePhysicalDevices(v.instance, &gc, nullptr);
    if (gc == 0) return false;
    std::vector<VkPhysicalDevice> gpus(gc);
    vkEnumeratePhysicalDevices(v.instance, &gc, gpus.data());
    v.gpu = gpus[0];

    uint32_t qc = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(v.gpu, &qc, nullptr);
    std::vector<VkQueueFamilyProperties> qps(qc);
    vkGetPhysicalDeviceQueueFamilyProperties(v.gpu, &qc, qps.data());
    bool found = false;
    for (uint32_t i = 0; i < qc; ++i) {
        VkBool32 present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(v.gpu, i, v.surface, &present);
        if ((qps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) {
            v.queue_family = i;
            found = true;
            break;
        }
    }
    if (!found) return false;

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = v.queue_family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    const char* dev_ext = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = &dev_ext;
    if (vkCreateDevice(v.gpu, &dci, nullptr, &v.device) != VK_SUCCESS) return false;
    vkGetDeviceQueue(v.device, v.queue_family, 0, &v.queue);

    VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = v.queue_family;
    vkCreateCommandPool(v.device, &cpci, nullptr, &v.cmd_pool);
    VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cbai.commandPool = v.cmd_pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    vkAllocateCommandBuffers(v.device, &cbai, &v.cmd);

    VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    vkCreateSemaphore(v.device, &sci, nullptr, &v.sem_acq);
    vkCreateSemaphore(v.device, &sci, nullptr, &v.sem_ren);
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    vkCreateFence(v.device, &fci, nullptr, &v.fence);

    return create_swapchain(v, win);
}

void shutdown_vk(LauncherVk& v) {
    if (!v.device) return;
    vkDeviceWaitIdle(v.device);
    destroy_swapchain(v);
    if (v.render_pass) vkDestroyRenderPass(v.device, v.render_pass, nullptr);
    if (v.fence) vkDestroyFence(v.device, v.fence, nullptr);
    if (v.sem_acq) vkDestroySemaphore(v.device, v.sem_acq, nullptr);
    if (v.sem_ren) vkDestroySemaphore(v.device, v.sem_ren, nullptr);
    if (v.cmd_pool) vkDestroyCommandPool(v.device, v.cmd_pool, nullptr);
    vkDestroyDevice(v.device, nullptr);
    if (v.surface) vkDestroySurfaceKHR(v.instance, v.surface, nullptr);
    if (v.instance) vkDestroyInstance(v.instance, nullptr);
}

void apply_launcher_style() {
    ImGuiStyle& s = ImGui::GetStyle();
    ImGui::StyleColorsDark(&s);
    s.WindowRounding = 0.0f;
    s.FrameRounding = 6.0f;
    s.GrabRounding = 4.0f;
    s.WindowPadding = ImVec2(20.0f, 18.0f);
    s.FramePadding = ImVec2(10.0f, 7.0f);
    s.ItemSpacing = ImVec2(10.0f, 9.0f);
    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.08f, 0.09f, 0.12f, 1.0f);
    c[ImGuiCol_FrameBg] = ImVec4(0.14f, 0.17f, 0.23f, 1.0f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.20f, 0.25f, 0.34f, 1.0f);
    c[ImGuiCol_Button] = ImVec4(0.20f, 0.30f, 0.46f, 1.0f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.27f, 0.42f, 0.64f, 1.0f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.32f, 0.49f, 0.74f, 1.0f);
    c[ImGuiCol_PlotHistogram] = ImVec4(0.30f, 0.55f, 0.96f, 1.0f);
    c[ImGuiCol_CheckMark] = ImVec4(0.42f, 0.75f, 1.0f, 1.0f);
}

}  // namespace

extern "C" bool echo_run_launcher(const char* initial_game_dir, const char* reason,
                                  char* out_game_dir, size_t out_size) {
    if (!SDL_WasInit(SDL_INIT_VIDEO)) {
        if (SDL_Init(SDL_INIT_VIDEO) != 0) return false;
    }

    SDL_Window* win = SDL_CreateWindow("echo-recomp — Launcher", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       960, 620, SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE);
    if (!win) return false;

    LauncherVk vk{};
    if (!init_vk(vk, win)) {
        shutdown_vk(vk);
        SDL_DestroyWindow(win);
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    apply_launcher_style();
    ImGui_ImplSDL2_InitForVulkan(win);

    ImGui_ImplVulkan_InitInfo init{};
    init.ApiVersion = VK_API_VERSION_1_1;
    init.Instance = vk.instance;
    init.PhysicalDevice = vk.gpu;
    init.Device = vk.device;
    init.QueueFamily = vk.queue_family;
    init.Queue = vk.queue;
    init.RenderPass = vk.render_pass;
    init.MinImageCount = std::max<uint32_t>(2, static_cast<uint32_t>(vk.images.size()));
    init.ImageCount = std::max<uint32_t>(2, static_cast<uint32_t>(vk.images.size()));
    init.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    init.DescriptorPoolSize = 8;
    ImGui_ImplVulkan_Init(&init);

    std::string root = repo_root_guess();
    char game_buf[1024];
    snprintf(game_buf, sizeof(game_buf), "%s", (initial_game_dir && initial_game_dir[0]) ? initial_game_dir : "../game");

    bool has_gen = dir_ok(root + "/generated") && file_ok(root + "/generated/main_table.c");
    bool do_gen = !has_gen;
    bool do_jt = !has_gen;
    bool do_cmake = true;

    BuildState state;
    if (reason && reason[0]) {
        state.append(std::string("[launcher] ") + reason + "\n");
    }

    bool quit = false;
    bool play = false;

    while (!quit && !play) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            ImGui_ImplSDL2_ProcessEvent(&ev);
            if (ev.type == SDL_QUIT) quit = true;
            if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_CLOSE) quit = true;
        }
        if (quit) break;

        int dw = 0, dh = 0;
        SDL_Vulkan_GetDrawableSize(win, &dw, &dh);
        if (dw > 0 && dh > 0 && (static_cast<uint32_t>(dw) != vk.extent.width || static_cast<uint32_t>(dh) != vk.extent.height)) {
            vkDeviceWaitIdle(vk.device);
            destroy_swapchain(vk);
            create_swapchain(vk, win);
        }

        vkWaitForFences(vk.device, 1, &vk.fence, VK_TRUE, UINT64_MAX);
        uint32_t img_idx = 0;
        VkResult ar = vkAcquireNextImageKHR(vk.device, vk.swapchain, UINT64_MAX, vk.sem_acq, VK_NULL_HANDLE, &img_idx);
        if (ar == VK_ERROR_OUT_OF_DATE_KHR) {
            vkDeviceWaitIdle(vk.device);
            destroy_swapchain(vk);
            create_swapchain(vk, win);
            continue;
        }
        vkResetFences(vk.device, 1, &vk.fence);

        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

        ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(static_cast<float>(vk.extent.width), static_cast<float>(vk.extent.height)),
                                 ImGuiCond_Always);
        ImGui::Begin("echo-recomp Launcher", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoCollapse);

        ImGui::SetWindowFontScale(1.35f);
        ImGui::TextUnformatted("echo-recomp");
        ImGui::SetWindowFontScale(1.0f);
        ImGui::SameLine();
        ImGui::TextDisabled("  v0.1.0  |  Game Library Builder & Launcher");
        ImGui::Separator();
        ImGui::Spacing();

        std::string val_msg;
        bool game_ok = validate_game_dir(game_buf, val_msg);
        char lib_path[1280];
        bool lib_ok = gamelib_find(game_buf, lib_path, sizeof(lib_path));
        bool busy = state.running.load(std::memory_order_acquire);

        ImGui::TextUnformatted("Extracted Game Directory (contains exefs/ and romfs/)");
        ImGui::PushItemWidth(-120.0f);
        ImGui::InputText("##game_dir", game_buf, sizeof(game_buf));
        ImGui::PopItemWidth();
        ImGui::SameLine();
        if (ImGui::Button("Browse...", ImVec2(105, 0))) {
            std::string picked = pick_directory_dialog(game_buf);
            if (!picked.empty()) snprintf(game_buf, sizeof(game_buf), "%s", picked.c_str());
        }
        ImGui::TextColored(game_ok ? ImVec4(0.30f, 0.85f, 0.55f, 1.0f) : ImVec4(0.96f, 0.72f, 0.30f, 1.0f), "%s",
                           val_msg.c_str());

        if (lib_ok) {
            ImGui::TextColored(ImVec4(0.30f, 0.85f, 0.55f, 1.0f), "Game library ready: %s", lib_path);
        } else {
            ImGui::TextColored(ImVec4(0.96f, 0.72f, 0.30f, 1.0f),
                               "Game library (%s) not built yet. Build it below to play.", ECHO_GAMELIB_NAME);
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::TextUnformatted("Build steps (LASRecomp-style dynamic gamelib)");
        ImGui::BeginDisabled(busy);
        ImGui::Checkbox("1. Generate C sources from game exefs (tools/gen.py)", &do_gen);
        ImGui::Checkbox("2. Resolve indirect jump tables (tools/fix_jumptables.py)", &do_jt);
        ImGui::Checkbox("3. Compile shared library libecho_game.so (CMake)", &do_cmake);
        ImGui::EndDisabled();

        ImGui::Spacing();
        ImGui::BeginDisabled(!lib_ok || !game_ok || busy);
        if (ImGui::Button("  PLAY  ", ImVec2(130, 38))) play = true;
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(busy || !game_ok || (!do_gen && !do_jt && !do_cmake));
        if (ImGui::Button("Build Game Library", ImVec2(180, 38))) {
            start_build_thread(state, root, game_buf, do_gen, do_jt, do_cmake);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (busy) {
            if (ImGui::Button("Cancel Build", ImVec2(130, 38))) {
                state.cancel.store(true);
                int pid = state.active_pid.load();
                if (pid > 0) kill(pid, SIGTERM);
            }
            ImGui::SameLine();
        }
        if (ImGui::Button("Quit", ImVec2(90, 38))) quit = true;

        ImGui::Spacing();
        ImGui::ProgressBar(state.progress.load(), ImVec2(-1, 18), state.get_status().c_str());

        ImGui::BeginChild("BuildLog", ImVec2(0, 0), true, ImGuiWindowFlags_HorizontalScrollbar);
        {
            std::lock_guard lock(state.mu);
            ImGui::TextUnformatted(state.log.c_str());
            if (busy && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 20.0f) ImGui::SetScrollHereY(1.0f);
        }
        ImGui::EndChild();

        ImGui::End();
        ImGui::Render();

        vkResetCommandBuffer(vk.cmd, 0);
        VkCommandBufferBeginInfo cbbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(vk.cmd, &cbbi);

        VkClearValue clear{};
        clear.color = {{0.08f, 0.09f, 0.12f, 1.0f}};
        VkRenderPassBeginInfo rpbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rpbi.renderPass = vk.render_pass;
        rpbi.framebuffer = vk.fbs[img_idx];
        rpbi.renderArea = {{0, 0}, vk.extent};
        rpbi.clearValueCount = 1;
        rpbi.pClearValues = &clear;
        vkCmdBeginRenderPass(vk.cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), vk.cmd);
        vkCmdEndRenderPass(vk.cmd);
        vkEndCommandBuffer(vk.cmd);

        VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &vk.sem_acq;
        si.pWaitDstStageMask = &wait_stage;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &vk.cmd;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &vk.sem_ren;
        vkQueueSubmit(vk.queue, 1, &si, vk.fence);

        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &vk.sem_ren;
        pi.swapchainCount = 1;
        pi.pSwapchains = &vk.swapchain;
        pi.pImageIndices = &img_idx;
        vkQueuePresentKHR(vk.queue, &pi);
    }

    if (state.running.load()) {
        state.cancel.store(true);
        int pid = state.active_pid.load();
        if (pid > 0) kill(pid, SIGTERM);
    }

    vkDeviceWaitIdle(vk.device);
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    shutdown_vk(vk);
    SDL_DestroyWindow(win);

    if (play && out_game_dir && out_size > 0) {
        snprintf(out_game_dir, out_size, "%s", game_buf);
    }
    return play;
}
