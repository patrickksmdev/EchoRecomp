#include "launcher.h"
#include "gamelib.h"
#include "nnsdk/nvn/menu.h"

#include <SDL2/SDL.h>
#include <SDL2/SDL_vulkan.h>
#include <dirent.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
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

enum class Page { MAIN, SETUP, SETTINGS };

struct ResPreset {
    const char* label;
    int w;
    int h;
};
constexpr ResPreset kResPresets[] = {
    {"1280 x 720 (HD)", 1280, 720},
    {"1920 x 1080 (Full HD)", 1920, 1080},
    {"2560 x 1440 (2K QHD)", 2560, 1440},
    {"3840 x 2160 (4K UHD)", 3840, 2160},
};
constexpr int kNumResPresets = static_cast<int>(sizeof(kResPresets) / sizeof(kResPresets[0]));

bool file_ok(const std::string& p) {
    struct stat st{};
    return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool dir_ok(const std::string& p) {
    struct stat st{};
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::string data_dir_config_path() {
    const char* xdg_cfg = getenv("XDG_CONFIG_HOME");
    const char* home = getenv("HOME");
    if (xdg_cfg && xdg_cfg[0]) {
        mkdir(xdg_cfg, 0755);
        std::string dir = std::string(xdg_cfg) + "/echo-recomp";
        mkdir(dir.c_str(), 0755);
        return dir + "/data_dir.txt";
    }
    if (home && home[0]) {
        std::string cfg = std::string(home) + "/.config";
        mkdir(cfg.c_str(), 0755);
        std::string dir = cfg + "/echo-recomp";
        mkdir(dir.c_str(), 0755);
        return dir + "/data_dir.txt";
    }
    return "";
}

void save_custom_data_dir(const std::string& path) {
    if (path.empty()) return;
    mkdir(path.c_str(), 0755);
    setenv("NIER_DATA", path.c_str(), 1);
    std::string cfg = data_dir_config_path();
    if (cfg.empty()) return;
    FILE* f = fopen(cfg.c_str(), "wb");
    if (f) {
        fprintf(f, "%s\n", path.c_str());
        fclose(f);
    }
}

std::string nier_data_dir() {
    const char* d = getenv("NIER_DATA");
    return (d && d[0]) ? std::string(d) : std::string(".");
}

void save_game_dir(const std::string& path) {
    if (path.empty()) return;
    std::string dir = nier_data_dir();
    mkdir(dir.c_str(), 0755);
    std::string p = dir + "/game_dir.txt";
    FILE* f = fopen(p.c_str(), "wb");
    if (f) {
        fprintf(f, "%s\n", path.c_str());
        fclose(f);
    }
}

bool flag_exists(const char* name) {
    return access((nier_data_dir() + "/" + name).c_str(), F_OK) == 0;
}

void set_flag_file(const char* name, bool present) {
    std::string p = nier_data_dir() + "/" + name;
    if (present) {
        FILE* f = fopen(p.c_str(), "wb");
        if (f) fclose(f);
    } else {
        unlink(p.c_str());
    }
}

bool validate_game_dir(const std::string& dir, std::string& out_msg) {
    if (dir.empty() || !dir_ok(dir)) {
        out_msg = "Folder not found. Choose the folder containing exefs and romfs.";
        return false;
    }
    int found = 0;
    std::string missing;
    if (file_ok(dir + "/exefs/main")) found++;
    else missing += "exefs/main ";
    if (file_ok(dir + "/exefs/subsdk0")) found++;
    else missing += "exefs/subsdk0 ";
    if (dir_ok(dir + "/romfs")) found++;
    else missing += "romfs ";

    if (found < 3) {
        out_msg = "Game files incomplete (" + std::to_string(found) + "/3). Missing: " + missing;
        return false;
    }
    out_msg = "Game files look good!";
    return true;
}

struct LauncherPaths {
    std::string tools_root;  // Contains tools/gen.py, tools/fix_jumptables.py, runtime/src/{cpu,simd,gamelib}.h
    std::string work_root;   // Writable dir for generated/ and build/ (or $NIER_DATA for AppImage)
    bool is_appimage = false;
};

LauncherPaths detect_paths() {
    LauncherPaths out;
    char exe[1024];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    std::string dir = ".";
    if (n > 0) {
        exe[n] = '\0';
        std::string p(exe);
        auto slash = p.rfind('/');
        if (slash != std::string::npos) dir = p.substr(0, slash);
    }

    const char* appimg = getenv("APPIMAGE");
    if (appimg && appimg[0]) {
        out.is_appimage = true;
    }

    if (file_ok(dir + "/../tools/gen.py") && file_ok(dir + "/../CMakeLists.txt")) {
        out.tools_root = dir + "/..";
    } else if (file_ok(dir + "/tools/gen.py") && file_ok(dir + "/CMakeLists.txt")) {
        out.tools_root = dir;
    } else if (file_ok(dir + "/../share/echo-recomp/tools/gen.py")) {
        out.tools_root = dir + "/../share/echo-recomp";
        out.is_appimage = true;
    } else {
        out.tools_root = ".";
    }

    if (out.is_appimage || access(out.tools_root.c_str(), W_OK) != 0) {
        out.work_root = nier_data_dir();
    } else {
        out.work_root = out.tools_root;
    }
    return out;
}

std::string pick_directory_dialog(const char* title = "Choose Folder") {
    std::string zcmd = std::string("zenity --file-selection --directory --title='") + title + "' 2>/dev/null";
    std::string kcmd = std::string("kdialog --getexistingdirectory . '") + title + "' 2>/dev/null";
    const char* cmds[] = {zcmd.c_str(), kcmd.c_str()};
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
    std::string log_path;
    FILE* log_fp = nullptr;
    std::atomic<bool> running{false};
    std::atomic<bool> cancel{false};
    std::atomic<int> active_pid{-1};
    std::atomic<float> progress{0.0f};
    std::string status = "Ready to set up.";
    std::atomic<bool> finished_ok{false};
    std::atomic<bool> failed{false};

    void open_log_file() {
        std::lock_guard lock(mu);
        if (log_fp) {
            fclose(log_fp);
            log_fp = nullptr;
        }
        std::string dir = nier_data_dir();
        mkdir(dir.c_str(), 0755);
        log_path = dir + "/launcher.log";
        log_fp = fopen(log_path.c_str(), "wb");
    }

    void close_log_file() {
        std::lock_guard lock(mu);
        if (log_fp) {
            fflush(log_fp);
            fclose(log_fp);
            log_fp = nullptr;
        }
    }

    void append(const std::string& line) {
        std::lock_guard lock(mu);
        log += line;
        if (log.size() > 128 * 1024) {
            log.erase(0, log.size() - 96 * 1024);
        }
        if (log_fp) {
            fwrite(line.data(), 1, line.size(), log_fp);
            fflush(log_fp);
        }
        fwrite(line.data(), 1, line.size(), stderr);
        fflush(stderr);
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
        // Restore host LD_LIBRARY_PATH so system tools (xz, tar, curl, clang, python3)
        // never load older bundled libraries from the AppImage (e.g. liblzma.so.5).
        if (const char* orig_ld = getenv("ECHO_ORIG_LD_LIBRARY_PATH")) {
            if (orig_ld[0] != '\0') {
                setenv("LD_LIBRARY_PATH", orig_ld, 1);
            } else {
                unsetenv("LD_LIBRARY_PATH");
            }
        } else if (getenv("APPIMAGE") || getenv("APPDIR")) {
            unsetenv("LD_LIBRARY_PATH");
        }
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

void fnv1a_update_bytes(uint64_t& h, const void* data, size_t len) {
    const unsigned char* p = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
}

bool fnv1a_update_file(uint64_t& h, const std::string& path, const std::string& tag) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    fnv1a_update_bytes(h, tag.data(), tag.size());
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        fnv1a_update_bytes(h, buf, n);
    }
    fclose(f);
    return true;
}

struct BuildStamp {
    unsigned int abi = 0;
    std::string gen;    // tools/gen.py + tools/fix_jumptables.py
    std::string hdr;    // runtime/src/{cpu,simd,simd_fp}.h
    std::string entry;  // tools/gamelib_entry.c + runtime/src/gamelib.h
};

BuildStamp compute_build_stamp(const LauncherPaths& paths) {
    BuildStamp st;
    st.abi = static_cast<unsigned int>(ECHO_GAMELIB_ABI);
    const std::string& troot = paths.tools_root;

    auto hash_hex = [](uint64_t h) {
        char hex[32];
        snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(h));
        return std::string(hex);
    };

    uint64_t h_gen = 14695981039346656037ULL;
    fnv1a_update_file(h_gen, troot + "/tools/gen.py", "tools/gen.py");
    fnv1a_update_file(h_gen, troot + "/tools/fix_jumptables.py", "tools/fix_jumptables.py");
    st.gen = hash_hex(h_gen);

    uint64_t h_hdr = 14695981039346656037ULL;
    fnv1a_update_file(h_hdr, troot + "/runtime/src/cpu.h", "runtime/src/cpu.h");
    fnv1a_update_file(h_hdr, troot + "/runtime/src/simd.h", "runtime/src/simd.h");
    fnv1a_update_file(h_hdr, troot + "/runtime/src/simd_fp.h", "runtime/src/simd_fp.h");
    st.hdr = hash_hex(h_hdr);

    uint64_t h_entry = 14695981039346656037ULL;
    fnv1a_update_file(h_entry, troot + "/tools/gamelib_entry.c", "tools/gamelib_entry.c");
    fnv1a_update_file(h_entry, troot + "/runtime/src/gamelib.h", "runtime/src/gamelib.h");
    st.entry = hash_hex(h_entry);

    return st;
}

bool is_local_dev_gamelib(const char* game_dir) {
    LauncherPaths paths = detect_paths();
    if (paths.is_appimage) return false;

    char found[1280];
    if (!gamelib_find(game_dir, found, sizeof(found))) return false;

    char exe[1024];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n <= 0) return false;
    exe[n] = '\0';
    std::string exe_dir(exe);
    auto slash = exe_dir.rfind('/');
    if (slash == std::string::npos) return false;
    exe_dir = exe_dir.substr(0, slash);

    std::string local_lib = exe_dir + "/" + ECHO_GAMELIB_NAME;
    return local_lib == found;
}

std::string gamelib_stamp_path() {
    return nier_data_dir() + "/libecho_game.abi";
}

bool read_gamelib_stamp(BuildStamp& out) {
    std::string p = gamelib_stamp_path();
    FILE* f = fopen(p.c_str(), "rb");
    if (!f) return false;

    out = BuildStamp{};
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (sscanf(line, "abi=%u", &out.abi) == 1) continue;
        if (strncmp(line, "gen=", 4) == 0) {
            out.gen = line + 4;
            continue;
        }
        if (strncmp(line, "hdr=", 4) == 0) {
            out.hdr = line + 4;
            continue;
        }
        if (strncmp(line, "entry=", 6) == 0) {
            out.entry = line + 6;
            continue;
        }
        // Legacy format: single line with just the ABI integer.
        if (out.abi == 0) sscanf(line, "%u", &out.abi);
    }
    fclose(f);
    return true;
}

bool gamelib_stamp_matches(const LauncherPaths& paths) {
    BuildStamp disk;
    if (!read_gamelib_stamp(disk)) return false;
    BuildStamp cur = compute_build_stamp(paths);
    return disk.abi == cur.abi &&
           !disk.gen.empty() && disk.gen == cur.gen &&
           !disk.hdr.empty() && disk.hdr == cur.hdr &&
           !disk.entry.empty() && disk.entry == cur.entry;
}

void write_gamelib_stamp(const LauncherPaths& paths) {
    std::string dir = nier_data_dir();
    mkdir(dir.c_str(), 0755);
    std::string p = gamelib_stamp_path();
    BuildStamp cur = compute_build_stamp(paths);
    FILE* f = fopen(p.c_str(), "wb");
    if (f) {
        fprintf(f, "abi=%u\ngen=%s\nhdr=%s\nentry=%s\n",
                cur.abi, cur.gen.c_str(), cur.hdr.c_str(), cur.entry.c_str());
        fclose(f);
    }
}

void remove_gamelib_stamp() {
    unlink(gamelib_stamp_path().c_str());
}

void print_progress(float pct, const char* text) {
    if (pct < 0.0f) pct = 0.0f;
    if (pct > 1.0f) pct = 1.0f;
    fprintf(stdout, "progress %.2f %s\n", pct, text);
    fflush(stdout);
}

struct RebuildPlan {
    bool do_gen = false;
    bool do_jt = false;
    bool clean_all_obj = false;
    bool clean_entry_obj = false;
    bool outdated = false;
};

RebuildPlan make_rebuild_plan(const LauncherPaths& paths, bool lib_exists) {
    RebuildPlan plan;
    bool has_gen = dir_ok(paths.work_root + "/generated") && file_ok(paths.work_root + "/generated/main_table.c");
    if (!has_gen) {
        plan.do_gen = true;
        plan.do_jt = true;
        plan.clean_all_obj = true;
        plan.outdated = lib_exists;
        return plan;
    }
    if (!lib_exists) {
        return plan;
    }

    BuildStamp disk;
    if (!read_gamelib_stamp(disk)) {
        // Legacy or missing stamp: do a safe full rebuild once to record per-component hashes.
        plan.do_gen = true;
        plan.do_jt = true;
        plan.clean_all_obj = true;
        plan.outdated = true;
        return plan;
    }

    BuildStamp cur = compute_build_stamp(paths);
    bool abi_diff = disk.abi != cur.abi;
    bool gen_diff = disk.gen.empty() || disk.gen != cur.gen;
    bool hdr_diff = disk.hdr.empty() || disk.hdr != cur.hdr;
    bool entry_diff = disk.entry.empty() || disk.entry != cur.entry;

    if (abi_diff || gen_diff) {
        plan.do_gen = true;
        plan.do_jt = true;
    }
    if (abi_diff || hdr_diff) {
        plan.clean_all_obj = true;
    } else if (entry_diff) {
        plan.clean_entry_obj = true;
    }
    plan.outdated = abi_diff || gen_diff || hdr_diff || entry_diff;
    return plan;
}

bool run_build_sync(BuildState& st, const LauncherPaths& paths, const std::string& game_dir,
                    bool do_gen, bool do_jt, bool do_cmake, bool clean_all_obj, bool clean_entry_obj,
                    bool emit_progress) {
    {
        std::lock_guard lock(st.mu);
        st.log.clear();
    }
    st.open_log_file();
    st.running.store(true);
    st.cancel.store(false);
    st.finished_ok.store(false);
    st.failed.store(false);
    st.progress.store(0.05f);

    const std::string& troot = paths.tools_root;
    const std::string& wroot = paths.work_root;
    std::string py = file_ok(troot + "/.venv/bin/python") ? (troot + "/.venv/bin/python") :
                     file_ok(wroot + "/.venv/bin/python") ? (wroot + "/.venv/bin/python") : "python3";
    std::string py_env = dir_ok(troot + "/pylibs") ? ("PYTHONPATH='" + troot + "/pylibs' ") : "";
    std::string gen_dir = wroot + "/generated";
    std::string build_dir = wroot + "/build";
    int total = (do_gen ? 2 : 0) + (do_jt ? 1 : 0) + (do_cmake ? 1 : 0);
    if (total == 0) total = 1;
    int done = 0;

    auto report_step = [&](const char* msg) {
        st.set_status(msg);
        if (emit_progress) {
            print_progress(st.progress.load(std::memory_order_relaxed), msg);
        }
    };

    auto check_cancel = [&]() {
        if (st.cancel.load(std::memory_order_relaxed)) {
            st.append("\nCancelled.\n");
            st.set_status("Setup cancelled.");
            return true;
        }
        return false;
    };

    bool ok = false;
    try {
        if (!file_ok(troot + "/tools/gen.py")) {
            throw std::runtime_error("tools/gen.py not found at " + troot);
        }

        if (do_cmake) {
            remove_gamelib_stamp();
        }

        bool use_staging = do_gen && dir_ok(gen_dir) && file_ok(gen_dir + "/main_table.c");
        std::string gen_target = use_staging ? (wroot + "/generated_tmp") : gen_dir;

        if (do_gen) {
            std::string prep_dir = use_staging ? ("rm -rf '" + gen_target + "' && mkdir -p '" + gen_target + "'")
                                               : ("mkdir -p '" + gen_target + "'");
            report_step("Reading game modules (subsdk0)...");
            std::string c1 = prep_dir + " && " + py_env + "'" + py + "' '" + troot + "/tools/gen.py' subsdk0 '" +
                             game_dir + "/exefs/subsdk0' 0x7100000000 '" + gen_target + "' --simd c";
            if (run_shell_stream(c1, st) != 0) throw std::runtime_error("Failed while reading subsdk0");
            if (check_cancel()) goto out;
            st.progress.store(static_cast<float>(++done) / total);

            report_step("Reading game modules (main)...");
            std::string c2 = py_env + "'" + py + "' '" + troot + "/tools/gen.py' main '" + game_dir +
                             "/exefs/main' 0x7101000000 '" + gen_target + "' --simd c";
            if (run_shell_stream(c2, st) != 0) throw std::runtime_error("Failed while reading main");
            if (check_cancel()) goto out;
            st.progress.store(static_cast<float>(++done) / total);
        }

        if (do_jt) {
            report_step("Resolving jump tables...");
            std::string c3 = py_env + "'" + py + "' '" + troot + "/tools/fix_jumptables.py' --gen-dir '" + gen_target +
                             "' --nso '" + game_dir + "/exefs/main'";
            if (run_shell_stream(c3, st) != 0) throw std::runtime_error("Failed while resolving jump tables");
            if (check_cancel()) goto out;
            st.progress.store(static_cast<float>(++done) / total);
        }

        if (use_staging) {
            report_step("Syncing changed generated files...");
            std::string sync_cmd =
                "changed=0; kept=0; removed=0; "
                "for f in '" + gen_target + "'/*; do "
                "  [ -f \"$f\" ] || continue; "
                "  base=$(basename \"$f\"); dst='" + gen_dir + "'\"/$base\"; "
                "  if [ -f \"$dst\" ] && cmp -s \"$f\" \"$dst\"; then "
                "    kept=$((kept+1)); "
                "  else "
                "    cp -f \"$f\" \"$dst\"; changed=$((changed+1)); "
                "  fi; "
                "done; "
                "for dst in '" + gen_dir + "'/*.c; do "
                "  [ -f \"$dst\" ] || continue; "
                "  base=$(basename \"$dst\"); "
                "  if [ ! -e '" + gen_target + "'\"/$base\" ] && [ \"$base\" != \"\" ]; then "
                "    rm -f \"$dst\"; rm -f '" + wroot + "/obj/'\"$base.o\"; removed=$((removed+1)); "
                "  fi; "
                "done; "
                "rm -rf '" + gen_target + "'; "
                "echo \"[sync] updated=$changed unchanged=$kept removed=$removed\"";
            if (run_shell_stream(sync_cmd, st) != 0) throw std::runtime_error("Failed while syncing generated files");
            if (check_cancel()) goto out;
        }

        if (do_cmake) {
            report_step("Compiling game library (this may take a few minutes)...");
            std::string c4;
            if (!paths.is_appimage && file_ok(troot + "/CMakeLists.txt") && access(troot.c_str(), W_OK) == 0) {
                c4 = "cmake -S '" + troot + "' -B '" + build_dir +
                     "' -DCMAKE_BUILD_TYPE=Release && cmake --build '" + build_dir +
                     "' --target echo_game -j$(nproc)";
            } else {
                std::string out_so = nier_data_dir() + "/libecho_game.so";
                std::string obj_dir = wroot + "/obj";
                std::string inc_dir = troot + "/runtime/src";
                std::string entry_c = troot + "/tools/gamelib_entry.c";
                std::string clean_cmd;
                if (clean_all_obj) {
                    clean_cmd = "rm -rf '" + obj_dir + "' && ";
                } else if (clean_entry_obj) {
                    clean_cmd = "rm -f '" + obj_dir + "/gamelib_entry.c.o' && ";
                }
                std::string tc_dir = wroot + "/toolchain";
                std::string zig_dir = tc_dir + "/zig-0.17.0";
                std::string zig_wrap = tc_dir + "/zig-cc";
                std::string zig_url = "https://ziglang.org/download/0.17.0/zig-x86_64-linux-0.17.0.tar.xz";
                std::string zig_sha = "1cbe9df9f27e6b78d14ccbca43b6703a404ef79ef1c463de901d7f088d4e2026";
                c4 = clean_cmd + "mkdir -p '" + nier_data_dir() + "' '" + obj_dir + "' && "
                     "ECHO_CC=$(command -v clang || command -v gcc || true); "
                     "if [ -z \"$ECHO_CC\" ]; then "
                     "ZIG_DIR='" + zig_dir + "'; ZIG_WRAP='" + zig_wrap + "'; "
                     "if [ ! -x \"$ZIG_DIR/zig\" ]; then "
                     "echo '[cc] No system clang/gcc found; downloading portable Zig 0.17.0 compiler...'; "
                     "mkdir -p '" + tc_dir + "' && "
                     "DL='" + tc_dir + "/zig-x86_64-linux-0.17.0.tar.xz'; "
                     "curl -fL --proto '=https' -o \"$DL.part\" '" + zig_url + "' && mv -f \"$DL.part\" \"$DL\" || exit 1; "
                     "GOT=$(sha256sum \"$DL\" | cut -d' ' -f1); "
                     "if [ \"$GOT\" != '" + zig_sha + "' ]; then "
                     "rm -f \"$DL\"; echo 'ERROR: Zig archive sha256 mismatch' >&2; exit 1; fi; "
                     "rm -rf '" + tc_dir + "/zig-x86_64-linux-0.17.0' \"$ZIG_DIR\" && "
                     "tar -xJf \"$DL\" -C '" + tc_dir + "' && mv '" + tc_dir + "/zig-x86_64-linux-0.17.0' \"$ZIG_DIR\" && rm -f \"$DL\" || exit 1; "
                     "for d in \"$ZIG_DIR/lib/libc/include\"/*; do case \"$(basename \"$d\")\" in *linux*|*glibc*) ;; *) rm -rf \"$d\" ;; esac; done; "
                     "for d in \"$ZIG_DIR/lib/libc\"/*; do case \"$(basename \"$d\")\" in include|glibc) ;; *) rm -rf \"$d\" ;; esac; done; "
                     "rm -rf \"$ZIG_DIR/lib/libcxx\" \"$ZIG_DIR/lib/libcxxabi\" \"$ZIG_DIR/lib/libtsan\" \"$ZIG_DIR/lib/docs\" \"$ZIG_DIR/doc\"; "
                     "fi && "
                     "printf '#!/bin/sh\\nHERE=$(dirname \"$0\")\\nexport ZIG_GLOBAL_CACHE_DIR=\"$HERE/cache\"\\nexport ZIG_LOCAL_CACHE_DIR=\"$HERE/cache\"\\nexec \"$HERE/zig-0.17.0/zig\" cc \"$@\"\\n' > \"$ZIG_WRAP\" && "
                     "chmod +x \"$ZIG_WRAP\" && "
                     "ECHO_CC=\"$ZIG_WRAP\"; "
                     "fi && "
                     "export ECHO_CC ECHO_INC_DIR='" + inc_dir + "' ECHO_OBJ_DIR='" + obj_dir + "' && "
                     "printf '%s\\0' '" + gen_dir + "'/*.c '" + entry_c + "' | "
                     "xargs -0 -P $(nproc) -n 1 sh -c 'base=$(basename \"$1\"); out=\"$ECHO_OBJ_DIR/$base.o\"; "
                     "if [ ! \"$out\" -nt \"$1\" ]; then echo \"[cc] $base\"; "
                     "\"$ECHO_CC\" -O2 -fPIC -Wno-unused-variable -Wno-unused-label -Wno-parentheses "
                     "-Wno-shift-count-overflow -Wno-unused-function -Wno-unused-but-set-variable "
                     "-I\"$ECHO_INC_DIR\" -c \"$1\" -o \"$out\" || exit 255; fi' _ && "
                     "echo '[ld] Linking libecho_game.so...' && "
                     "\"$ECHO_CC\" -shared -Wl,--allow-shlib-undefined '" + obj_dir + "'/*.o -o '" + out_so + "'";
            }
            if (run_shell_stream(c4, st) != 0) throw std::runtime_error("Failed while compiling the game library");
            if (check_cancel()) goto out;
            st.progress.store(static_cast<float>(++done) / total);
        }

        write_gamelib_stamp(paths);
        st.progress.store(1.0f);
        st.finished_ok.store(true);
        st.append("\nAll done! You can click PLAY now.\n");
        st.set_status("Game files ready!");
        if (emit_progress) {
            print_progress(1.0f, "Game library ready");
        }
        ok = true;
    } catch (const std::exception& e) {
        st.failed.store(true);
        st.append(std::string("\nError: ") + e.what() + "\n");
        st.set_status(std::string(e.what()) + " (open Details for log)");
    }
out:
    st.close_log_file();
    st.running.store(false);
    return ok;
}

void start_build_thread(BuildState& st, const LauncherPaths& paths, const std::string& game_dir,
                        bool do_gen, bool do_jt, bool do_cmake, bool clean_all_obj, bool clean_entry_obj) {
    std::thread([&st, paths, game_dir, do_gen, do_jt, do_cmake, clean_all_obj, clean_entry_obj]() {
        run_build_sync(st, paths, game_dir, do_gen, do_jt, do_cmake, clean_all_obj, clean_entry_obj, false);
    }).detach();
}

// Standalone Vulkan context for the pre-boot launcher window.
struct LauncherVk {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    uint32_t queue_family = 0;
    VkQueue queue = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D extent{1120, 660};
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
    int w = 1120, h = 660;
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

void apply_style(float scale) {
    ImGuiStyle& s = ImGui::GetStyle();
    s = ImGuiStyle();
    ImGui::StyleColorsDark(&s);
    s.WindowRounding = 12.0f;
    s.ChildRounding = 10.0f;
    s.FrameRounding = 7.0f;
    s.GrabRounding = 6.0f;
    s.PopupRounding = 8.0f;
    s.WindowBorderSize = 1.0f;
    s.WindowPadding = ImVec2(26.0f, 22.0f);
    s.FramePadding = ImVec2(14.0f, 9.0f);
    s.ItemSpacing = ImVec2(12.0f, 10.0f);

    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.07f, 0.08f, 0.11f, 0.94f);
    c[ImGuiCol_ChildBg] = ImVec4(0.05f, 0.06f, 0.09f, 0.92f);
    c[ImGuiCol_Border] = ImVec4(0.32f, 0.38f, 0.50f, 0.38f);
    c[ImGuiCol_FrameBg] = ImVec4(0.13f, 0.16f, 0.22f, 1.0f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.19f, 0.24f, 0.33f, 1.0f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.24f, 0.30f, 0.42f, 1.0f);
    c[ImGuiCol_Button] = ImVec4(0.16f, 0.20f, 0.28f, 0.92f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.24f, 0.32f, 0.46f, 1.0f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.30f, 0.40f, 0.58f, 1.0f);
    c[ImGuiCol_PlotHistogram] = ImVec4(0.95f, 0.72f, 0.26f, 1.0f);  // warm gold accent (LASRecomp vibe)
    c[ImGuiCol_CheckMark] = ImVec4(0.95f, 0.76f, 0.34f, 1.0f);

    s.ScaleAllSizes(scale);
    ImGui::GetIO().FontGlobalScale = scale;
}

void draw_background(ImDrawList* dl, float w, float h) {
    // Smooth dark atmospheric gradient with a subtle golden/blue ambient glow on the right.
    ImU32 top_l = IM_COL32(12, 15, 24, 255);
    ImU32 top_r = IM_COL32(20, 26, 44, 255);
    ImU32 bot_l = IM_COL32(8, 10, 16, 255);
    ImU32 bot_r = IM_COL32(22, 19, 30, 255);
    dl->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(w, h), top_l, top_r, bot_r, bot_l);

    // Subtle concentric decorative arcs on the right side.
    ImVec2 center(w * 0.78f, h * 0.48f);
    for (int i = 0; i < 4; ++i) {
        float r = std::min(w, h) * (0.24f + i * 0.14f);
        dl->AddCircle(center, r, IM_COL32(240, 190, 90, 18 - i * 3), 96, 1.5f);
    }
    dl->AddCircleFilled(center, std::min(w, h) * 0.18f, IM_COL32(90, 130, 210, 16), 64);
    dl->AddCircleFilled(center, std::min(w, h) * 0.08f, IM_COL32(245, 196, 98, 22), 48);

    // Vertical left panel fade for crisp menu readability.
    dl->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(w * 0.56f, h),
                                IM_COL32(6, 8, 13, 185), IM_COL32(6, 8, 13, 0),
                                IM_COL32(6, 8, 13, 0), IM_COL32(6, 8, 13, 210));
}

bool menu_item_button(const char* label, bool primary, bool enabled, float width, float height) {
    ImGui::BeginDisabled(!enabled);
    if (primary) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.86f, 0.64f, 0.22f, 0.96f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.95f, 0.74f, 0.30f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.76f, 0.54f, 0.16f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.07f, 0.05f, 1.0f));
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.17f, 0.24f, 0.78f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.24f, 0.29f, 0.40f, 0.92f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.30f, 0.36f, 0.50f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.93f, 0.95f, 0.98f, 1.0f));
    }
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.08f, 0.5f));
    bool clicked = ImGui::Button(label, ImVec2(width, height));
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(4);
    ImGui::EndDisabled();
    return clicked;
}

}  // namespace

extern "C" bool echo_run_launcher(const char* initial_game_dir, const char* reason,
                                  char* out_game_dir, size_t out_size) {
    if (!SDL_WasInit(SDL_INIT_VIDEO)) {
        if (SDL_Init(SDL_INIT_VIDEO) != 0) return false;
    }

    SDL_Window* win = SDL_CreateWindow("echo-recomp", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       1120, 660, SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE);
    if (!win) return false;

    LauncherVk vk{};
    if (!init_vk(vk, win)) {
        shutdown_vk(vk);
        SDL_DestroyWindow(win);
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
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

    LauncherPaths paths = detect_paths();
    char game_buf[1024];
    snprintf(game_buf, sizeof(game_buf), "%s", (initial_game_dir && initial_game_dir[0]) ? initial_game_dir : "../game");
    char data_buf[1024];
    snprintf(data_buf, sizeof(data_buf), "%s", nier_data_dir().c_str());

    bool initial_lib_present = gamelib_present(game_buf);
    bool is_local_dev = is_local_dev_gamelib(game_buf);
    RebuildPlan plan = is_local_dev ? RebuildPlan{} : make_rebuild_plan(paths, initial_lib_present);
    bool initial_lib_outdated = initial_lib_present && !is_local_dev && plan.outdated;
    bool do_gen = is_local_dev ? !(dir_ok(paths.work_root + "/generated") && file_ok(paths.work_root + "/generated/main_table.c"))
                               : plan.do_gen;
    bool do_jt = is_local_dev ? do_gen : plan.do_jt;
    bool do_cmake = true;
    bool show_details = false;

    Page page = initial_lib_present ? Page::MAIN : Page::SETUP;
    BuildState state;
    if (reason && reason[0]) state.append(std::string(reason) + "\n");

    float last_scale = 0.0f;
    bool quit = false;
    bool play = false;

    while (!quit && !play) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            ImGui_ImplSDL2_ProcessEvent(&ev);
            if (ev.type == SDL_QUIT) quit = true;
            if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_CLOSE) quit = true;
            if (ev.type == SDL_KEYDOWN && ev.key.keysym.sym == SDLK_ESCAPE && page != Page::MAIN &&
                !state.running.load()) {
                page = Page::MAIN;
            }
        }
        if (quit) break;

        int dw = 0, dh = 0;
        SDL_Vulkan_GetDrawableSize(win, &dw, &dh);
        if (dw > 0 && dh > 0 && (static_cast<uint32_t>(dw) != vk.extent.width || static_cast<uint32_t>(dh) != vk.extent.height)) {
            vkDeviceWaitIdle(vk.device);
            destroy_swapchain(vk);
            create_swapchain(vk, win);
        }

        const float scale = std::clamp(vk.extent.height / 660.0f, 0.9f, 2.0f);
        if (std::fabs(scale - last_scale) > 0.04f) {
            apply_style(scale);
            last_scale = scale;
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

        const float W = static_cast<float>(vk.extent.width);
        const float H = static_cast<float>(vk.extent.height);
        draw_background(ImGui::GetBackgroundDrawList(), W, H);

        std::string val_msg;
        bool game_ok = validate_game_dir(game_buf, val_msg);
        char lib_path[1280];
        bool lib_ok = gamelib_find(game_buf, lib_path, sizeof(lib_path));
        bool ready = game_ok && lib_ok;
        bool busy = state.running.load(std::memory_order_acquire);
        bool lib_outdated = lib_ok && !busy && !is_local_dev_gamelib(game_buf) &&
                            !state.finished_ok.load(std::memory_order_acquire) && initial_lib_outdated;

        if (page == Page::MAIN) {
            // Left-aligned vertical start screen menu (LASRecomp layout)
            const float mx = W * 0.08f;
            const float my = H * 0.17f;
            const float btn_w = std::clamp(W * 0.25f, 230.0f, 340.0f);
            const float btn_h = 46.0f * scale;

            ImGui::SetNextWindowPos(ImVec2(mx, my), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(btn_w + 40.0f, H * 0.72f), ImGuiCond_Always);
            ImGui::Begin("##main_menu", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove);

            ImGui::SetWindowFontScale(1.85f);
            ImGui::TextColored(ImVec4(0.98f, 0.96f, 0.90f, 1.0f), "echo-recomp");
            ImGui::SetWindowFontScale(1.0f);
            ImGui::TextColored(ImVec4(0.68f, 0.74f, 0.85f, 1.0f), "Final Fantasy Resonance (v1.0.1)  |  v0.3.3");
            ImGui::Dummy(ImVec2(0, 28.0f * scale));

            if (menu_item_button("PLAY", true, ready && !busy, btn_w, btn_h)) {
                play = true;
            }
            if (!ready) {
                ImGui::PushTextWrapPos(btn_w);
                ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.42f, 1.0f), "Set up your game files to play.");
                ImGui::PopTextWrapPos();
            } else if (lib_outdated) {
                ImGui::PushTextWrapPos(btn_w + 40.0f);
                ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.42f, 1.0f),
                                   "New version detected. Rebuild in GAME FILES to update, or click PLAY to launch the current build.");
                ImGui::PopTextWrapPos();
            }
            ImGui::Dummy(ImVec2(0, 6.0f * scale));

            if (menu_item_button("GAME FILES", false, true, btn_w, btn_h)) {
                page = Page::SETUP;
            }
            ImGui::Dummy(ImVec2(0, 4.0f * scale));
            if (menu_item_button("SETTINGS", false, true, btn_w, btn_h)) {
                page = Page::SETTINGS;
            }
            ImGui::Dummy(ImVec2(0, 4.0f * scale));
            if (menu_item_button("QUIT", false, true, btn_w, btn_h)) {
                quit = true;
            }

            // Bottom-left compact status indicator
            ImGui::SetCursorPosY(H * 0.64f);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImVec2 dot = ImGui::GetCursorScreenPos();
            dot.x += 6.0f * scale;
            dot.y += 9.0f * scale;
            ImU32 dot_col = ready ? IM_COL32(76, 217, 139, 255) : IM_COL32(245, 184, 76, 255);
            dl->AddCircleFilled(dot, 5.0f * scale, dot_col, 16);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 18.0f * scale);
            ImGui::TextColored(ready ? ImVec4(0.75f, 0.92f, 0.82f, 1.0f) : ImVec4(0.95f, 0.82f, 0.54f, 1.0f),
                               ready ? "Game files ready" : "Game files not set up");

            ImGui::End();
        } else if (page == Page::SETUP) {
            const float cw = std::clamp(W * 0.72f, 540.0f, 820.0f);
            const float ch = show_details ? std::clamp(H * 0.86f, 490.0f, 610.0f) : std::clamp(H * 0.68f, 400.0f, 480.0f);
            ImGui::SetNextWindowPos(ImVec2(W * 0.5f, H * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            ImGui::SetNextWindowSize(ImVec2(cw, ch), ImGuiCond_Always);
            ImGui::Begin("##setup_card", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoCollapse);

            ImGui::SetWindowFontScale(1.35f);
            ImGui::TextColored(ImVec4(0.98f, 0.96f, 0.90f, 1.0f), "Set up your game files");
            ImGui::SetWindowFontScale(1.0f);
            ImGui::PushTextWrapPos(cw - 48.0f);
            ImGui::TextColored(ImVec4(0.72f, 0.77f, 0.86f, 1.0f),
                               "Choose the folder containing your extracted Final Fantasy Resonance v1.0.1 "
                               "game files (exefs and romfs folders). This builds the game on your PC - it takes "
                               "a few minutes and you only do it once.");
            ImGui::PopTextWrapPos();
            ImGui::Spacing();

            ImGui::BeginDisabled(busy);
            ImGui::PushItemWidth(-155.0f * scale);
            ImGui::InputText("##game_dir", game_buf, sizeof(game_buf));
            ImGui::PopItemWidth();
            ImGui::SameLine();
            if (ImGui::Button("Choose folder...", ImVec2(140.0f * scale, 0))) {
                std::string picked = pick_directory_dialog("Choose Game Folder (with exefs and romfs)");
                if (!picked.empty()) snprintf(game_buf, sizeof(game_buf), "%s", picked.c_str());
            }
            ImGui::EndDisabled();

            ImGui::TextColored(game_ok ? ImVec4(0.32f, 0.85f, 0.56f, 1.0f) : ImVec4(0.96f, 0.74f, 0.32f, 1.0f),
                               "%s", val_msg.c_str());

            ImGui::Spacing();
            ImGui::TextColored(ImVec4(0.72f, 0.77f, 0.86f, 1.0f),
                               "Install / Data folder (compiled game, saves, mods, settings):");
            ImGui::BeginDisabled(busy);
            ImGui::PushItemWidth(-155.0f * scale);
            if (ImGui::InputText("##data_dir", data_buf, sizeof(data_buf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                save_custom_data_dir(data_buf);
                if (paths.is_appimage || access(paths.tools_root.c_str(), W_OK) != 0) paths.work_root = data_buf;
            }
            ImGui::PopItemWidth();
            ImGui::SameLine();
            if (ImGui::Button("Choose...##data", ImVec2(140.0f * scale, 0))) {
                std::string picked = pick_directory_dialog("Choose Install / Data Folder");
                if (!picked.empty()) {
                    snprintf(data_buf, sizeof(data_buf), "%s", picked.c_str());
                    save_custom_data_dir(data_buf);
                    if (paths.is_appimage || access(paths.tools_root.c_str(), W_OK) != 0) paths.work_root = data_buf;
                }
            }
            ImGui::EndDisabled();

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            if (busy || state.progress.load() > 0.0f) {
                ImGui::ProgressBar(state.progress.load(), ImVec2(-1, 22.0f * scale), "");
                ImGui::TextColored(state.failed.load() ? ImVec4(1.0f, 0.45f, 0.45f, 1.0f)
                                                       : ImVec4(0.84f, 0.88f, 0.94f, 1.0f),
                                   "%s", state.get_status().c_str());
                ImGui::Spacing();
            } else if (ready && lib_outdated) {
                ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.42f, 1.0f),
                                   "Your game library was built with a different version. Click Rebuild Game to update, or PLAY NOW to launch as-is.");
                ImGui::Spacing();
            } else if (ready) {
                ImGui::TextColored(ImVec4(0.32f, 0.85f, 0.56f, 1.0f),
                                   "Your game is already compiled and ready to play.");
                ImGui::Spacing();
            }

            // Action row
            ImGui::BeginDisabled(busy || !game_ok);
            const char* build_label = ready ? "Rebuild Game" : "Set up & Play";
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.86f, 0.64f, 0.22f, 0.96f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.95f, 0.74f, 0.30f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.76f, 0.54f, 0.16f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.07f, 0.05f, 1.0f));
            if (state.failed.load(std::memory_order_relaxed)) show_details = true;
            if (ImGui::Button(build_label, ImVec2(170.0f * scale, 40.0f * scale))) {
                save_custom_data_dir(data_buf);
                save_game_dir(game_buf);
                if (paths.is_appimage || access(paths.tools_root.c_str(), W_OK) != 0) paths.work_root = data_buf;
                show_details = false;
                start_build_thread(state, paths, game_buf, do_gen, do_jt, do_cmake,
                                   plan.clean_all_obj, plan.clean_entry_obj);
            }
            ImGui::PopStyleColor(4);
            ImGui::EndDisabled();

            if (ready && !busy) {
                ImGui::SameLine();
                if (ImGui::Button("PLAY NOW", ImVec2(130.0f * scale, 40.0f * scale))) {
                    play = true;
                }
            }
            if (busy) {
                ImGui::SameLine();
                if (ImGui::Button("Cancel", ImVec2(110.0f * scale, 40.0f * scale))) {
                    state.cancel.store(true);
                    int pid = state.active_pid.load();
                    if (pid > 0) kill(pid, SIGTERM);
                }
            }

            ImGui::SameLine();
            ImGui::BeginDisabled(busy);
            if (ImGui::Button("Back", ImVec2(95.0f * scale, 40.0f * scale))) {
                page = Page::MAIN;
            }
            ImGui::EndDisabled();

            ImGui::SameLine();
            if (ImGui::Button(show_details ? "Hide details" : "Details & log", ImVec2(125.0f * scale, 40.0f * scale))) {
                show_details = !show_details;
            }

            if (show_details) {
                ImGui::Spacing();
                ImGui::BeginDisabled(busy);
                ImGui::Checkbox("Regenerate C code", &do_gen);
                ImGui::SameLine();
                ImGui::Checkbox("Resolve jump tables", &do_jt);
                ImGui::SameLine();
                ImGui::Checkbox("Compile library", &do_cmake);
                ImGui::EndDisabled();

                ImGui::TextDisabled("Log file: %s/launcher.log", nier_data_dir().c_str());
                ImGui::BeginChild("BuildLog", ImVec2(0, 0), true, ImGuiWindowFlags_HorizontalScrollbar);
                {
                    std::lock_guard lock(state.mu);
                    ImGui::TextUnformatted(state.log.c_str());
                    if (busy && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 20.0f) ImGui::SetScrollHereY(1.0f);
                }
                ImGui::EndChild();
            }

            ImGui::End();
        } else if (page == Page::SETTINGS) {
            const float cw = std::clamp(W * 0.50f, 440.0f, 580.0f);
            ImGui::SetNextWindowPos(ImVec2(W * 0.5f, H * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            ImGui::SetNextWindowSize(ImVec2(cw, 0.0f), ImGuiCond_Always);
            ImGui::Begin("##settings_card", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoCollapse);

            ImGui::SetWindowFontScale(1.35f);
            ImGui::TextColored(ImVec4(0.98f, 0.96f, 0.90f, 1.0f), "Settings");
            ImGui::SetWindowFontScale(1.0f);
            ImGui::TextColored(ImVec4(0.68f, 0.74f, 0.85f, 1.0f),
                               "You can also press F1 in game to change these anytime.");
            ImGui::Separator();
            ImGui::Spacing();

            bool fs = echo_menu_fullscreen();
            if (ImGui::Checkbox("Fullscreen Borderless (F11 / Alt+Enter)", &fs)) {
                echo_menu_set_fullscreen(fs);
            }

            int cur_w = echo_menu_window_width();
            int cur_h = echo_menu_window_height();
            int cur_idx = -1;
            for (int i = 0; i < kNumResPresets; ++i) {
                if (kResPresets[i].w == cur_w && kResPresets[i].h == cur_h) cur_idx = i;
            }
            char custom_lbl[64];
            const char* preview = (cur_idx >= 0) ? kResPresets[cur_idx].label : custom_lbl;
            if (cur_idx < 0) snprintf(custom_lbl, sizeof(custom_lbl), "%d x %d (Custom)", cur_w, cur_h);
            if (ImGui::BeginCombo("Window Resolution", preview)) {
                for (int i = 0; i < kNumResPresets; ++i) {
                    bool sel = (i == cur_idx);
                    if (ImGui::Selectable(kResPresets[i].label, sel)) {
                        echo_menu_set_window_size(kResPresets[i].w, kResPresets[i].h);
                    }
                    if (sel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            bool unlock60 = flag_exists("60fps");
            if (ImGui::Checkbox("Unlock 60 FPS", &unlock60)) {
                set_flag_file("60fps", unlock60);
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            if (ImGui::Button("Back", ImVec2(110.0f * scale, 38.0f * scale))) {
                page = Page::MAIN;
            }

            ImGui::End();
        }

        ImGui::Render();

        vkResetCommandBuffer(vk.cmd, 0);
        VkCommandBufferBeginInfo cbbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(vk.cmd, &cbbi);

        VkClearValue clear{};
        clear.color = {{0.05f, 0.06f, 0.09f, 1.0f}};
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
        save_game_dir(game_buf);
        snprintf(out_game_dir, out_size, "%s", game_buf);
    }
    return play;
}

extern "C" bool echo_gamelib_needs_update(const char* game_dir, char* out_reason, size_t out_size) {
    if (!gamelib_present(game_dir)) return false;
    if (is_local_dev_gamelib(game_dir)) return false;
    LauncherPaths paths = detect_paths();
    if (gamelib_stamp_matches(paths)) return false;
    if (out_reason && out_size > 0) {
        snprintf(out_reason, out_size,
                 "Game library was built with an older version. Rebuild in GAME FILES to update, or click PLAY to launch the existing build.");
    }
    return true;
}

extern "C" int echo_prepare_headless(const char* game_dir_c) {
    std::string game_dir = game_dir_c ? game_dir_c : "";
    std::string msg;
    if (!validate_game_dir(game_dir, msg)) {
        fprintf(stdout, "wrong-input game %s\n", msg.c_str());
        fflush(stdout);
        return 1;
    }

    LauncherPaths paths = detect_paths();
    if (gamelib_present(game_dir.c_str()) && gamelib_stamp_matches(paths)) {
        save_game_dir(game_dir);
        print_progress(1.0f, "Already built");
        return 0;
    }

    bool lib_present = gamelib_present(game_dir.c_str());
    RebuildPlan plan = make_rebuild_plan(paths, lib_present);
    bool do_gen = plan.do_gen;
    bool do_jt = plan.do_jt;
    bool do_cmake = true;

    BuildState state;
    if (!run_build_sync(state, paths, game_dir, do_gen, do_jt, do_cmake,
                        plan.clean_all_obj, plan.clean_entry_obj, true)) {
        fprintf(stderr, "%s\n", state.get_status().c_str());
        fflush(stderr);
        return 1;
    }

    save_game_dir(game_dir);
    return 0;
}
