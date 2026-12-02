#!/usr/bin/env python3
"""Simple tkinter GUI wrapper around build.py for Metal Gear Solid: Integral (New 3DS)."""

from __future__ import annotations

import os
import queue
import subprocess
import sys
import threading
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox, scrolledtext, ttk

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from build import discover_discs  # noqa: E402


class MgsBuilderApp(tk.Tk):
    def __init__(self) -> None:
        super().__init__()
        self.title("Metal Gear Solid: Integral — New 3DS Builder")
        self.geometry("760x580")
        self.minsize(680, 520)

        self.bg = "#0e1515"
        self.panel = "#152020"
        self.fg = "#e6f2ec"
        self.accent = "#4ab58a"
        self.muted = "#8ca89c"
        self.configure(bg=self.bg)

        self.log_queue: queue.Queue[str | None] = queue.Queue()
        self.proc: subprocess.Popen[str] | None = None
        self.building = False

        detected = discover_discs([], None, None, None)
        self.disc1_var = tk.StringVar(value=str(detected[1]) if 1 in detected else "")
        self.disc2_var = tk.StringVar(value=str(detected[2]) if 2 in detected else "")
        self.disc3_var = tk.StringVar(value=str(detected[3]) if 3 in detected else "")
        self.sd_var = tk.StringVar(value="")
        self.cia_var = tk.BooleanVar(value=False)
        self.clean_var = tk.BooleanVar(value=False)
        self.status_var = tk.StringVar(value="Select your Disc 1 .bin (and optional Disc 3 VR .bin) to build.")

        self._build_ui()
        self.after(100, self._poll_log)

    def _build_ui(self) -> None:
        style = ttk.Style(self)
        try:
            style.theme_use("clam")
        except tk.TclError:
            pass
        style.configure("TProgressbar", troughcolor=self.panel, background=self.accent, bordercolor=self.panel)

        header = tk.Frame(self, bg=self.bg, padx=16, pady=12)
        header.pack(fill=tk.X)
        tk.Label(
            header,
            text="METAL GEAR SOLID: INTEGRAL — NEW 3DS BUILDER",
            font=("Segoe UI", 13, "bold"),
            fg=self.accent,
            bg=self.bg,
        ).pack(anchor="w")
        tk.Label(
            header,
            text="Extracts, lifts, patches, and compiles your legal disc dumps into a native New 3DS .3dsx / .cia.",
            font=("Segoe UI", 9),
            fg=self.muted,
            bg=self.bg,
        ).pack(anchor="w", pady=(2, 0))

        form = tk.Frame(self, bg=self.panel, padx=14, pady=12, highlightbackground="#253a3a", highlightthickness=1)
        form.pack(fill=tk.X, padx=16, pady=(0, 10))
        form.columnconfigure(1, weight=1)

        self._add_file_row(form, 0, "Disc 1 .bin (Required):", self.disc1_var, self._pick_bin)
        self._add_file_row(form, 1, "Disc 3 VR .bin (Optional):", self.disc3_var, self._pick_bin)
        self._add_file_row(form, 2, "Disc 2 .bin (SD copy only):", self.disc2_var, self._pick_bin)
        self._add_file_row(form, 3, "3DS SD Card (Optional):", self.sd_var, self._pick_dir)

        opts = tk.Frame(form, bg=self.panel)
        opts.grid(row=4, column=0, columnspan=3, sticky="w", pady=(8, 0))
        for text, var in (
            ("Also package .cia (requires Pillow, bannertool, makerom)", self.cia_var),
            ("Clean rebuild from scratch", self.clean_var),
        ):
            tk.Checkbutton(
                opts,
                text=text,
                variable=var,
                bg=self.panel,
                fg=self.fg,
                selectcolor=self.bg,
                activebackground=self.panel,
                activeforeground=self.fg,
                font=("Segoe UI", 9),
            ).pack(side=tk.LEFT, padx=(0, 16))

        actions = tk.Frame(self, bg=self.bg, padx=16)
        actions.pack(fill=tk.X, pady=(0, 8))

        self.build_btn = tk.Button(
            actions,
            text="Build New 3DS Port",
            command=self._start_build,
            bg=self.accent,
            fg="#07120e",
            activebackground="#62cfa1",
            font=("Segoe UI", 10, "bold"),
            relief=tk.FLAT,
            padx=18,
            pady=6,
            cursor="hand2",
        )
        self.build_btn.pack(side=tk.LEFT)

        self.open_btn = tk.Button(
            actions,
            text="Open build-3ds Folder",
            command=self._open_output,
            bg=self.panel,
            fg=self.fg,
            activebackground="#223535",
            font=("Segoe UI", 9),
            relief=tk.FLAT,
            padx=12,
            pady=6,
            cursor="hand2",
        )
        self.open_btn.pack(side=tk.LEFT, padx=(10, 0))

        self.progress = ttk.Progressbar(actions, mode="indeterminate", length=180)
        self.progress.pack(side=tk.RIGHT)

        tk.Label(
            self,
            textvariable=self.status_var,
            font=("Segoe UI", 9),
            fg=self.muted,
            bg=self.bg,
            anchor="w",
        ).pack(fill=tk.X, padx=16, pady=(0, 4))

        self.log = scrolledtext.ScrolledText(
            self,
            bg="#080d0d",
            fg="#cde6da",
            insertbackground=self.fg,
            font=("Consolas", 9),
            relief=tk.FLAT,
            borderwidth=6,
            state=tk.DISABLED,
        )
        self.log.pack(fill=tk.BOTH, expand=True, padx=16, pady=(0, 14))

    def _add_file_row(self, parent: tk.Frame, row: int, label: str, var: tk.StringVar, picker) -> None:
        tk.Label(parent, text=label, bg=self.panel, fg=self.fg, font=("Segoe UI", 9), anchor="w").grid(
            row=row, column=0, sticky="w", padx=(0, 10), pady=3
        )
        tk.Entry(
            parent,
            textvariable=var,
            bg=self.bg,
            fg=self.fg,
            insertbackground=self.fg,
            relief=tk.FLAT,
            font=("Segoe UI", 9),
        ).grid(row=row, column=1, sticky="ew", pady=3, ipady=3)
        tk.Button(
            parent,
            text="Browse...",
            command=lambda: picker(var),
            bg="#203232",
            fg=self.fg,
            activebackground="#2c4545",
            relief=tk.FLAT,
            font=("Segoe UI", 9),
            padx=10,
            cursor="hand2",
        ).grid(row=row, column=2, padx=(8, 0), pady=3)

    def _pick_bin(self, var: tk.StringVar) -> None:
        path = filedialog.askopenfilename(
            title="Select PS1 MODE2/2352 .bin disc image",
            filetypes=[("PS1 Disc Image (*.bin)", "*.bin"), ("All Files", "*.*")],
        )
        if path:
            var.set(path)

    def _pick_dir(self, var: tk.StringVar) -> None:
        path = filedialog.askdirectory(title="Select 3DS SD Card Root Folder / Drive")
        if path:
            var.set(path)

    def _append_log(self, text: str) -> None:
        self.log.configure(state=tk.NORMAL)
        self.log.insert(tk.END, text)
        self.log.see(tk.END)
        self.log.configure(state=tk.DISABLED)

    def _open_output(self) -> None:
        out_dir = ROOT / "build-3ds"
        out_dir.mkdir(parents=True, exist_ok=True)
        if os.name == "nt":
            os.startfile(str(out_dir))  # type: ignore[attr-defined]
        elif sys.platform == "darwin":
            subprocess.Popen(["open", str(out_dir)])
        else:
            subprocess.Popen(["xdg-open", str(out_dir)])

    def _start_build(self) -> None:
        if self.building:
            return
        d1 = self.disc1_var.get().strip()
        if not d1 and not (ROOT / "assets" / "disc1" / "SLPM_862.47").exists():
            messagebox.showwarning("Disc 1 Required", "Please select your Disc 1 (SLPM_862.47) .bin file first.")
            return

        cmd = [sys.executable, "-u", str(ROOT / "build.py")]
        if d1:
            cmd.extend(["--disc1", d1])
        d2 = self.disc2_var.get().strip()
        if d2:
            cmd.extend(["--disc2", d2])
        d3 = self.disc3_var.get().strip()
        if d3:
            cmd.extend(["--disc3", d3])
        else:
            cmd.append("--no-disc3")
        if self.cia_var.get():
            cmd.append("--cia")
        if self.clean_var.get():
            cmd.append("--clean")
        sd = self.sd_var.get().strip()
        if sd:
            cmd.extend(["--sd", sd])

        self.building = True
        self.build_btn.configure(state=tk.DISABLED, text="Building...")
        self.status_var.set("Running build pipeline...")
        self.progress.start(12)
        self.log.configure(state=tk.NORMAL)
        self.log.delete("1.0", tk.END)
        self.log.configure(state=tk.DISABLED)

        threading.Thread(target=self._run_worker, args=(cmd,), daemon=True).start()

    def _run_worker(self, cmd: list[str]) -> None:
        rc = 1
        try:
            self.proc = subprocess.Popen(
                cmd,
                cwd=ROOT,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                bufsize=1,
            )
            assert self.proc.stdout is not None
            for line in self.proc.stdout:
                self.log_queue.put(line)
            rc = self.proc.wait()
        except Exception as exc:
            self.log_queue.put(f"\n[ERROR] {exc}\n")
        finally:
            self.log_queue.put(f"__DONE__:{rc}")

    def _poll_log(self) -> None:
        try:
            while True:
                msg = self.log_queue.get_nowait()
                if msg is None:
                    continue
                if msg.startswith("__DONE__:"):
                    rc = int(msg.split(":", 1)[1])
                    self.building = False
                    self.progress.stop()
                    self.build_btn.configure(state=tk.NORMAL, text="Build New 3DS Port")
                    if rc == 0:
                        self.status_var.set("Build succeeded! Output is in build-3ds/.")
                        messagebox.showinfo("Build Succeeded", "mgs1.3dsx built successfully in build-3ds/!")
                    else:
                        self.status_var.set(f"Build failed (exit code {rc}). See log above.")
                else:
                    self._append_log(msg)
        except queue.Empty:
            pass
        self.after(100, self._poll_log)


if __name__ == "__main__":
    MgsBuilderApp().mainloop()
