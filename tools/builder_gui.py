#!/usr/bin/env python3
"""echo-recomp Compiler GUI (Tkinter, zero extra Python dependencies).

Guides users through:
  1. Validating extracted game files (exefs/main, exefs/subsdk0, romfs/)
  2. Fetching third-party dependencies (tools/setup.sh + Dear ImGui)
  3. Generating C sources from Switch NSOs (tools/gen.py)
  4. Resolving indirect jump tables (tools/fix_jumptables.py)
  5. Configuring & building the Release binary with CMake
  6. Launching echo_recomp
"""
import argparse
import os
import queue
import shutil
import subprocess
import sys
import threading
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox, scrolledtext, ttk

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_GAME_DIR = REPO_ROOT.parent / "game"
DEFAULT_BUILD_DIR = REPO_ROOT / "build"
GEN_DIR = REPO_ROOT / "generated"
IMGUI_DIR = REPO_ROOT / "third_party" / "imgui"
VENV_PYTHON = REPO_ROOT / ".venv" / "bin" / "python"

# Theme palette (dark slate matching echo-recomp ImGui overlay)
BG = "#14171f"
PANEL = "#1b202b"
FIELD = "#232a38"
FG = "#e6ebf5"
MUTED = "#8c99b0"
ACCENT = "#4c8bf5"
ACCENT_HOVER = "#639bff"
OK = "#4cd98b"
WARN = "#f5b84c"
ERR = "#ff6b6b"


def find_python() -> str:
    if VENV_PYTHON.is_file():
        return str(VENV_PYTHON)
    return sys.executable


def check_pkg(name: str) -> bool:
    if not shutil.which("pkg-config"):
        return False
    res = subprocess.run(
        ["pkg-config", "--exists", name],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    return res.returncode == 0


def check_dependencies() -> list[tuple[str, bool, str]]:
    items = [
        ("cmake", shutil.which("cmake") is not None, "CMake >= 3.22"),
        ("compiler", bool(shutil.which("clang") or shutil.which("gcc")), "clang or gcc"),
        ("git", shutil.which("git") is not None, "git"),
        ("sdl2", check_pkg("sdl2"), "pkg-config: sdl2"),
        ("vulkan", check_pkg("vulkan"), "pkg-config: vulkan"),
        (
            "ffmpeg",
            all(check_pkg(p) for p in ("libavcodec", "libavutil", "libswscale")),
            "libavcodec/libavutil/libswscale",
        ),
        ("third_party/eden", (REPO_ROOT / "third_party" / "eden").is_dir(), "run Setup step"),
        ("third_party/imgui", (IMGUI_DIR / "imgui.cpp").is_file(), "Dear ImGui sources"),
        ("generated/", any(GEN_DIR.glob("main_*.c")) if GEN_DIR.is_dir() else False, "lifted C sources"),
    ]
    return items


def validate_game_dir(game_dir: Path) -> tuple[bool, str]:
    if not game_dir.is_dir():
        return False, "Directory not found"
    missing = []
    if not (game_dir / "exefs" / "main").is_file():
        missing.append("exefs/main")
    if not (game_dir / "exefs" / "subsdk0").is_file():
        missing.append("exefs/subsdk0")
    if not (game_dir / "romfs").is_dir():
        missing.append("romfs/")
    if missing:
        return False, "Missing: " + ", ".join(missing)
    return True, "Valid game directory (exefs/main, exefs/subsdk0, romfs/)"


def print_cli_check() -> int:
    print(f"repo_root: {REPO_ROOT}")
    print(f"python: {find_python()}")
    ok, msg = validate_game_dir(DEFAULT_GAME_DIR)
    print(f"default_game_dir ({DEFAULT_GAME_DIR}): {'OK' if ok else 'WARN'} - {msg}")
    for name, present, hint in check_dependencies():
        status = "OK" if present else "MISSING"
        print(f"  [{status:7s}] {name:18s} ({hint})")
    return 0


class BuilderGUI(tk.Tk):
    def __init__(self) -> None:
        super().__init__()
        self.title("echo-recomp — Compiler GUI")
        self.geometry("920x700")
        self.minsize(780, 580)
        self.configure(bg=BG)

        self.log_queue: queue.Queue[tuple[str, str]] = queue.Queue()
        self.worker: threading.Thread | None = None
        self.active_proc: subprocess.Popen | None = None
        self.cancel_requested = False

        self.game_dir_var = tk.StringVar(value=str(DEFAULT_GAME_DIR))
        self.build_dir_var = tk.StringVar(value=str(DEFAULT_BUILD_DIR))
        self.jobs_var = tk.IntVar(value=max(1, os.cpu_count() or 4))
        self.build_type_var = tk.StringVar(value="Release")

        has_third_party = (REPO_ROOT / "third_party" / "eden").is_dir() and (IMGUI_DIR / "imgui.cpp").is_file()
        has_gen = GEN_DIR.is_dir() and any(GEN_DIR.glob("main_*.c"))

        self.step_setup_var = tk.BooleanVar(value=not has_third_party)
        self.step_gen_var = tk.BooleanVar(value=not has_gen)
        self.step_jt_var = tk.BooleanVar(value=not has_gen)
        self.step_cmake_var = tk.BooleanVar(value=True)

        self.status_var = tk.StringVar(value="Ready")
        self.game_valid_var = tk.StringVar()

        self._setup_styles()
        self._build_ui()
        self._refresh_game_validation()
        self._log_preflight()

        self.game_dir_var.trace_add("write", lambda *_: self._refresh_game_validation())
        self.after(60, self._drain_logs)
        self.protocol("WM_DELETE_WINDOW", self._on_close)

    def _setup_styles(self) -> None:
        style = ttk.Style(self)
        style.theme_use("clam")
        style.configure(".", background=BG, foreground=FG, fieldbackground=FIELD, bordercolor="#2f394d")
        style.configure("TFrame", background=BG)
        style.configure("Panel.TFrame", background=PANEL)
        style.configure("TLabel", background=BG, foreground=FG, font=("Sans", 10))
        style.configure("Panel.TLabel", background=PANEL, foreground=FG, font=("Sans", 10))
        style.configure("Muted.TLabel", background=PANEL, foreground=MUTED, font=("Sans", 9))
        style.configure("Title.TLabel", background=BG, foreground=FG, font=("Sans", 15, "bold"))
        style.configure("Subtitle.TLabel", background=BG, foreground=MUTED, font=("Sans", 9))
        style.configure("TCheckbutton", background=PANEL, foreground=FG, font=("Sans", 10))
        style.map("TCheckbutton", background=[("active", PANEL)])
        style.configure("TEntry", fieldbackground=FIELD, foreground=FG, insertcolor=FG, padding=5)
        style.configure("TCombobox", fieldbackground=FIELD, foreground=FG, background=FIELD, padding=4)
        style.configure("TSpinbox", fieldbackground=FIELD, foreground=FG, padding=4)
        style.configure("TButton", background=FIELD, foreground=FG, padding=(12, 7), font=("Sans", 10))
        style.map("TButton", background=[("active", "#2f3a50"), ("disabled", "#1a1f29")], foreground=[("disabled", MUTED)])
        style.configure("Accent.TButton", background=ACCENT, foreground="#ffffff", padding=(14, 7), font=("Sans", 10, "bold"))
        style.map("Accent.TButton", background=[("active", ACCENT_HOVER), ("disabled", "#2c3d59")], foreground=[("disabled", "#aab8cf")])
        style.configure("TProgressbar", background=ACCENT, troughcolor=FIELD, bordercolor=FIELD)

    def _build_ui(self) -> None:
        root = ttk.Frame(self, padding=16)
        root.pack(fill=tk.BOTH, expand=True)

        # Header
        ttk.Label(root, text="echo-recomp — Compiler GUI", style="Title.TLabel").pack(anchor=tk.W)
        ttk.Label(
            root,
            text="Static recompilation builder for Final Fantasy Resonance (Linux x86-64, Vulkan)",
            style="Subtitle.TLabel",
        ).pack(anchor=tk.W, pady=(2, 12))

        # Paths Panel
        paths = ttk.Frame(root, style="Panel.TFrame", padding=12)
        paths.pack(fill=tk.X, pady=(0, 10))
        paths.columnconfigure(1, weight=1)

        ttk.Label(paths, text="Game directory:", style="Panel.TLabel").grid(row=0, column=0, sticky=tk.W, padx=(0, 10), pady=4)
        ttk.Entry(paths, textvariable=self.game_dir_var).grid(row=0, column=1, sticky=tk.EW, pady=4)
        ttk.Button(paths, text="Browse...", command=self._browse_game).grid(row=0, column=2, padx=(8, 0), pady=4)

        self.game_valid_lbl = ttk.Label(paths, textvariable=self.game_valid_var, style="Muted.TLabel")
        self.game_valid_lbl.grid(row=1, column=1, columnspan=2, sticky=tk.W, pady=(0, 6))

        ttk.Label(paths, text="Build directory:", style="Panel.TLabel").grid(row=2, column=0, sticky=tk.W, padx=(0, 10), pady=4)
        ttk.Entry(paths, textvariable=self.build_dir_var).grid(row=2, column=1, sticky=tk.EW, pady=4)
        ttk.Button(paths, text="Browse...", command=self._browse_build).grid(row=2, column=2, padx=(8, 0), pady=4)

        opts = ttk.Frame(paths, style="Panel.TFrame")
        opts.grid(row=3, column=1, columnspan=2, sticky=tk.W, pady=(8, 0))
        ttk.Label(opts, text="Build type:", style="Panel.TLabel").pack(side=tk.LEFT, padx=(0, 6))
        ttk.Combobox(opts, textvariable=self.build_type_var, values=("Release", "RelWithDebInfo", "Debug"), state="readonly", width=15).pack(side=tk.LEFT, padx=(0, 16))
        ttk.Label(opts, text="Parallel jobs (-j):", style="Panel.TLabel").pack(side=tk.LEFT, padx=(0, 6))
        ttk.Spinbox(opts, from_=1, to=128, textvariable=self.jobs_var, width=6).pack(side=tk.LEFT)

        # Steps Panel
        steps = ttk.Frame(root, style="Panel.TFrame", padding=12)
        steps.pack(fill=tk.X, pady=(0, 10))
        ttk.Label(steps, text="Pipeline steps", style="Panel.TLabel", font=("Sans", 10, "bold")).pack(anchor=tk.W, pady=(0, 6))
        ttk.Checkbutton(steps, text="1. Setup dependencies (tools/setup.sh + clone Dear ImGui if missing)", variable=self.step_setup_var).pack(anchor=tk.W, pady=2)
        ttk.Checkbutton(steps, text="2. Generate C sources from game exefs (tools/gen.py: subsdk0 + main)", variable=self.step_gen_var).pack(anchor=tk.W, pady=2)
        ttk.Checkbutton(steps, text="3. Resolve indirect jump tables (tools/fix_jumptables.py)", variable=self.step_jt_var).pack(anchor=tk.W, pady=2)
        ttk.Checkbutton(steps, text="4. Configure & build with CMake", variable=self.step_cmake_var).pack(anchor=tk.W, pady=2)

        # Actions
        btns = ttk.Frame(root)
        btns.pack(fill=tk.X, pady=(0, 10))
        self.btn_build = ttk.Button(btns, text="Build Selected Steps", style="Accent.TButton", command=self._start_selected)
        self.btn_build.pack(side=tk.LEFT, padx=(0, 8))
        self.btn_quick = ttk.Button(btns, text="Quick Rebuild (CMake)", command=self._start_quick_build)
        self.btn_quick.pack(side=tk.LEFT, padx=(0, 8))
        self.btn_launch = ttk.Button(btns, text="Launch Game", command=self._launch_game)
        self.btn_launch.pack(side=tk.LEFT, padx=(0, 8))
        self.btn_cancel = ttk.Button(btns, text="Cancel", command=self._cancel, state=tk.DISABLED)
        self.btn_cancel.pack(side=tk.LEFT)

        ttk.Button(btns, text="Clear Log", command=self._clear_log).pack(side=tk.RIGHT)
        ttk.Button(btns, text="Check Deps", command=self._log_preflight).pack(side=tk.RIGHT, padx=(0, 8))

        # Progress & Status
        prog_frame = ttk.Frame(root)
        prog_frame.pack(fill=tk.X, pady=(0, 6))
        self.progress = ttk.Progressbar(prog_frame, mode="determinate", maximum=100)
        self.progress.pack(fill=tk.X, side=tk.TOP)
        ttk.Label(prog_frame, textvariable=self.status_var, style="Subtitle.TLabel").pack(anchor=tk.W, pady=(4, 0))

        # Log output
        self.log_text = scrolledtext.ScrolledText(
            root,
            bg="#0e1117",
            fg=FG,
            insertbackground=FG,
            relief=tk.FLAT,
            font=("Monospace", 9),
            wrap=tk.WORD,
            state=tk.DISABLED,
        )
        self.log_text.pack(fill=tk.BOTH, expand=True)
        self.log_text.tag_configure("ok", foreground=OK)
        self.log_text.tag_configure("warn", foreground=WARN)
        self.log_text.tag_configure("err", foreground=ERR)
        self.log_text.tag_configure("info", foreground="#7db4ff")
        self.log_text.tag_configure("muted", foreground=MUTED)

    def _browse_game(self) -> None:
        chosen = filedialog.askdirectory(initialdir=self.game_dir_var.get() or str(REPO_ROOT.parent))
        if chosen:
            self.game_dir_var.set(chosen)

    def _browse_build(self) -> None:
        chosen = filedialog.askdirectory(initialdir=self.build_dir_var.get() or str(REPO_ROOT))
        if chosen:
            self.build_dir_var.set(chosen)

    def _refresh_game_validation(self) -> None:
        ok, msg = validate_game_dir(Path(self.game_dir_var.get().strip()))
        self.game_valid_var.set(msg)
        self.game_valid_lbl.configure(foreground=OK if ok else WARN)

    def _log(self, msg: str, tag: str = "") -> None:
        self.log_queue.put((msg, tag))

    def _clear_log(self) -> None:
        self.log_text.configure(state=tk.NORMAL)
        self.log_text.delete("1.0", tk.END)
        self.log_text.configure(state=tk.DISABLED)

    def _drain_logs(self) -> None:
        try:
            while True:
                msg, tag = self.log_queue.get_nowait()
                self.log_text.configure(state=tk.NORMAL)
                self.log_text.insert(tk.END, msg, tag)
                self.log_text.see(tk.END)
                self.log_text.configure(state=tk.DISABLED)
        except queue.Empty:
            pass
        self.after(60, self._drain_logs)

    def _log_preflight(self) -> None:
        self._log("=== Environment Check ===\n", "info")
        for name, ok, hint in check_dependencies():
            tag = "ok" if ok else "warn"
            state = "OK     " if ok else "MISSING"
            self._log(f"  [{state}] {name:18s} ({hint})\n", tag)
        self._log(f"  [PYTHON ] {find_python()}\n\n", "muted")

    def _set_busy(self, busy: bool) -> None:
        self.btn_build.configure(state=tk.DISABLED if busy else tk.NORMAL)
        self.btn_quick.configure(state=tk.DISABLED if busy else tk.NORMAL)
        self.btn_cancel.configure(state=tk.NORMAL if busy else tk.DISABLED)

    def _start_selected(self) -> None:
        steps = []
        if self.step_setup_var.get():
            steps.append("setup")
        if self.step_gen_var.get():
            steps.append("gen")
        if self.step_jt_var.get():
            steps.append("jt")
        if self.step_cmake_var.get():
            steps.append("cmake")
        if not steps:
            messagebox.showinfo("echo-recomp", "Select at least one step to run.")
            return
        self._start_pipeline(steps)

    def _start_quick_build(self) -> None:
        self._start_pipeline(["cmake"])

    def _start_pipeline(self, steps: list[str]) -> None:
        if self.worker and self.worker.is_alive():
            return
        game_dir = Path(self.game_dir_var.get().strip())
        build_dir = Path(self.build_dir_var.get().strip())
        if ("gen" in steps or "jt" in steps):
            ok, msg = validate_game_dir(game_dir)
            if not ok:
                messagebox.showerror("Invalid game directory", msg)
                return

        self.cancel_requested = False
        self._set_busy(True)
        self.progress["value"] = 0
        self.worker = threading.Thread(
            target=self._run_pipeline,
            args=(steps, game_dir, build_dir, self.build_type_var.get(), max(1, int(self.jobs_var.get()))),
            daemon=True,
        )
        self.worker.start()

    def _run_cmd(self, cmd: list[str], cwd: Path) -> int:
        self._log(f"$ {' '.join(cmd)}\n", "info")
        self.active_proc = subprocess.Popen(
            cmd,
            cwd=str(cwd),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
        )
        assert self.active_proc.stdout is not None
        for line in self.active_proc.stdout:
            if self.cancel_requested:
                break
            self._log(line)
        rc = self.active_proc.wait()
        self.active_proc = None
        return rc

    def _run_pipeline(self, steps: list[str], game_dir: Path, build_dir: Path, build_type: str, jobs: int) -> None:
        py = find_python()
        total = len(steps)
        try:
            for idx, step in enumerate(steps, start=1):
                if self.cancel_requested:
                    self._log("\nCancelled by user.\n", "warn")
                    self.after(0, lambda: self.status_var.set("Cancelled"))
                    return

                self.after(0, lambda s=step, i=idx, t=total: self.status_var.set(f"Step {i}/{t}: {s}..."))
                self._log(f"\n=== Step {idx}/{total}: {step} ===\n", "info")

                if step == "setup":
                    rc = self._run_cmd(["bash", str(REPO_ROOT / "tools" / "setup.sh")], REPO_ROOT)
                    if rc != 0:
                        raise RuntimeError(f"tools/setup.sh failed (exit {rc})")
                    if not (IMGUI_DIR / "imgui.cpp").is_file():
                        rc = self._run_cmd(
                            ["git", "clone", "--depth", "1", "https://github.com/ocornut/imgui.git", str(IMGUI_DIR)],
                            REPO_ROOT,
                        )
                        if rc != 0:
                            raise RuntimeError(f"Failed to clone Dear ImGui (exit {rc})")

                elif step == "gen":
                    GEN_DIR.mkdir(parents=True, exist_ok=True)
                    gen_py = str(REPO_ROOT / "tools" / "gen.py")
                    rc = self._run_cmd(
                        [py, gen_py, "subsdk0", str(game_dir / "exefs" / "subsdk0"), "0x7100000000", str(GEN_DIR), "--simd", "c"],
                        REPO_ROOT,
                    )
                    if rc != 0:
                        raise RuntimeError(f"gen.py (subsdk0) failed (exit {rc})")
                    rc = self._run_cmd(
                        [py, gen_py, "main", str(game_dir / "exefs" / "main"), "0x7101000000", str(GEN_DIR), "--simd", "c"],
                        REPO_ROOT,
                    )
                    if rc != 0:
                        raise RuntimeError(f"gen.py (main) failed (exit {rc})")

                elif step == "jt":
                    jt_py = str(REPO_ROOT / "tools" / "fix_jumptables.py")
                    rc = self._run_cmd(
                        [py, jt_py, "--gen-dir", str(GEN_DIR), "--nso", str(game_dir / "exefs" / "main")],
                        REPO_ROOT,
                    )
                    if rc != 0:
                        raise RuntimeError(f"fix_jumptables.py failed (exit {rc})")

                elif step == "cmake":
                    cfg_cmd = ["cmake", "-S", str(REPO_ROOT), "-B", str(build_dir), f"-DCMAKE_BUILD_TYPE={build_type}"]
                    if shutil.which("ninja") and not (build_dir / "CMakeCache.txt").is_file():
                        cfg_cmd.extend(["-G", "Ninja"])
                    rc = self._run_cmd(cfg_cmd, REPO_ROOT)
                    if rc != 0:
                        raise RuntimeError(f"CMake configure failed (exit {rc})")
                    rc = self._run_cmd(["cmake", "--build", str(build_dir), f"-j{jobs}"], REPO_ROOT)
                    if rc != 0:
                        raise RuntimeError(f"CMake build failed (exit {rc})")

                pct = int((idx / total) * 100)
                self.after(0, lambda p=pct: self.progress.configure(value=p))

            self._log("\nAll selected steps completed successfully.\n", "ok")
            self.after(0, lambda: self.status_var.set("Build succeeded"))
        except Exception as exc:
            self._log(f"\nERROR: {exc}\n", "err")
            self.after(0, lambda e=str(exc): self.status_var.set(f"Failed: {e}"))
        finally:
            self.active_proc = None
            self.after(0, lambda: self._set_busy(False))

    def _cancel(self) -> None:
        self.cancel_requested = True
        if self.active_proc and self.active_proc.poll() is None:
            self._log("\nStopping active process...\n", "warn")
            self.active_proc.terminate()

    def _launch_game(self) -> None:
        exe = Path(self.build_dir_var.get().strip()) / "echo_recomp"
        if not exe.is_file():
            messagebox.showwarning("echo-recomp", f"Binary not found:\n{exe}\n\nBuild first.")
            return
        self._log(f"\nLaunching {exe}...\n", "info")
        subprocess.Popen([str(exe)], cwd=str(REPO_ROOT))

    def _on_close(self) -> None:
        if self.active_proc and self.active_proc.poll() is None:
            if not messagebox.askyesno("Quit", "A build process is still running. Cancel it and quit?"):
                return
            self._cancel()
        self.destroy()


def main() -> int:
    ap = argparse.ArgumentParser(description="echo-recomp Compiler GUI")
    ap.add_argument("--check", action="store_true", help="Run environment check in CLI mode and exit")
    args = ap.parse_args()
    if args.check:
        return print_cli_check()
    app = BuilderGUI()
    app.mainloop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
