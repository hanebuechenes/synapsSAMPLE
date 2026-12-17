#!/usr/bin/env python3
import json
import shutil
import subprocess
import threading
import tkinter as tk
from pathlib import Path
from tkinter import messagebox, ttk


class SynapsSampleGui(tk.Tk):
    def __init__(self, repo_dir: Path) -> None:
        super().__init__()
        self.repo_dir = repo_dir
        self.cli_bin = repo_dir / "build" / "synapssample_cli"
        self.title("synapsSAMPLE – Batch DSP Recorder GUI")
        self.geometry("1040x740")

        self.schema_data: dict = {}
        self.voice_widgets: dict[str, tk.Variable] = {}
        self.mod_entries: list[dict] = []
        self.keep_file_paths: list[Path] = []
        self.play_proc: subprocess.Popen | None = None

        self._build_top_bar()
        self._build_main_panes()
        self.load_schema()

    def _build_top_bar(self) -> None:
        top = ttk.Frame(self, padding=8)
        top.pack(fill=tk.X)

        ttk.Label(top, text="Run ID:").pack(side=tk.LEFT)
        self.run_id_var = tk.StringVar(value="gui_batch_01")
        ttk.Entry(top, textvariable=self.run_id_var, width=22).pack(side=tk.LEFT, padx=(4, 12))

        ttk.Label(top, text="Items:").pack(side=tk.LEFT)
        self.item_count_var = tk.IntVar(value=4)
        ttk.Spinbox(top, from_=1, to=500, textvariable=self.item_count_var, width=7).pack(side=tk.LEFT, padx=(4, 12))

        ttk.Label(top, text="Voice:").pack(side=tk.LEFT)
        self.voice_var = tk.StringVar()
        self.voice_combo = ttk.Combobox(top, textvariable=self.voice_var, state="readonly", width=22)
        self.voice_combo.pack(side=tk.LEFT, padx=(4, 12))
        self.voice_combo.bind("<<ComboboxSelected>>", lambda _e: self._rebuild_voice_params())

        ttk.Button(top, text="Reload Schema", command=self.load_schema).pack(side=tk.RIGHT)

    def _build_main_panes(self) -> None:
        body = ttk.PanedWindow(self, orient=tk.HORIZONTAL)
        body.pack(fill=tk.BOTH, expand=True, padx=8, pady=4)

        left = ttk.Frame(body, padding=6)
        right = ttk.Frame(body, padding=6)
        body.add(left, weight=1)
        body.add(right, weight=1)

        # Voice Parameter
        self.voice_frame = ttk.LabelFrame(left, text="Voice Parameters", padding=8)
        self.voice_frame.pack(fill=tk.X, pady=(0, 8))

        # Modifier Chain
        mod_header = ttk.Frame(left)
        mod_header.pack(fill=tk.X)
        ttk.Label(mod_header, text="Modifier Chain").pack(side=tk.LEFT)

        self.mod_type_var = tk.StringVar()
        self.mod_type_combo = ttk.Combobox(mod_header, textvariable=self.mod_type_var, state="readonly", width=22)
        self.mod_type_combo.pack(side=tk.LEFT, padx=(6, 4))
        ttk.Button(mod_header, text="+ Add", command=self.add_modifier_slot).pack(side=tk.LEFT)

        self.mods_container = ttk.Frame(left)
        self.mods_container.pack(fill=tk.BOTH, expand=True, pady=(6, 0))

        # Aktionen + Keep Samples + Log
        actions = ttk.Frame(right)
        actions.pack(fill=tk.X, pady=(0, 8))
        ttk.Button(actions, text="Run Job", command=lambda: self._start_cli_async("run")).pack(side=tk.LEFT, padx=(0, 6))
        ttk.Button(actions, text="Resume Run", command=lambda: self._start_cli_async("resume")).pack(side=tk.LEFT, padx=(0, 6))
        ttk.Button(actions, text="Summary", command=lambda: self._start_cli_async("summary")).pack(side=tk.LEFT)

        keep_box = ttk.LabelFrame(right, text="Keep Samples (Doppelklick oder Play)", padding=6)
        keep_box.pack(fill=tk.BOTH, expand=False, pady=(0, 8))

        list_row = ttk.Frame(keep_box)
        list_row.pack(fill=tk.X)
        self.keep_listbox = tk.Listbox(list_row, height=6, exportselection=False)
        self.keep_listbox.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        self.keep_listbox.bind("<Double-Button-1>", lambda _e: self.play_selected_keep())

        sb = ttk.Scrollbar(list_row, orient=tk.VERTICAL, command=self.keep_listbox.yview)
        sb.pack(side=tk.RIGHT, fill=tk.Y)
        self.keep_listbox.config(yscrollcommand=sb.set)

        play_btns = ttk.Frame(keep_box)
        play_btns.pack(fill=tk.X, pady=(6, 0))
        ttk.Button(play_btns, text="Play Selected", command=self.play_selected_keep).pack(side=tk.LEFT, padx=(0, 6))
        ttk.Button(play_btns, text="Stop", command=self.stop_playback).pack(side=tk.LEFT)

        ttk.Label(right, text="Output / Summary / Log").pack(anchor=tk.W)
        self.log_text = tk.Text(right, wrap=tk.NONE, height=20)
        self.log_text.pack(fill=tk.BOTH, expand=True)

    def _append_log(self, text: str) -> None:
        self.log_text.insert(tk.END, text + ("\n" if not text.endswith("\n") else ""))
        self.log_text.see(tk.END)

    def _update_keep_list(self, files: list[str]) -> None:
        self.keep_file_paths.clear()
        self.keep_listbox.delete(0, tk.END)
        for rel_or_abs in files:
            p = Path(rel_or_abs)
            if not p.is_absolute():
                p = self.repo_dir / p
            self.keep_file_paths.append(p)
            self.keep_listbox.insert(tk.END, p.name)

    def _detect_player(self) -> list[str] | None:
        if shutil.which("pw-play"):
            return ["pw-play"]
        if shutil.which("paplay"):
            return ["paplay"]
        if shutil.which("aplay"):
            return ["aplay", "-q"]
        if shutil.which("ffplay"):
            return ["ffplay", "-nodisp", "-autoexit", "-loglevel", "quiet"]
        return None

    def stop_playback(self) -> None:
        if self.play_proc and self.play_proc.poll() is None:
            self.play_proc.terminate()
            self.play_proc = None

    def play_selected_keep(self) -> None:
        sel = self.keep_listbox.curselection()
        if not sel:
            return
        idx = sel[0]
        if idx < 0 or idx >= len(self.keep_file_paths):
            return
        wav_path = self.keep_file_paths[idx]
        if not wav_path.exists():
            messagebox.showwarning("Datei fehlt", f"WAV nicht gefunden:\n{wav_path}")
            return
        player_cmd = self._detect_player()
        if not player_cmd:
            messagebox.showwarning("Kein Audio-Player", "Weder pw-play, paplay, aplay noch ffplay gefunden.")
            return

        self.stop_playback()
        cmd = player_cmd + [str(wav_path)]
        self._append_log(f"[play] {' '.join(cmd)}")
        try:
            self.play_proc = subprocess.Popen(cmd, cwd=self.repo_dir)
        except Exception as exc:
            messagebox.showerror("Playback-Fehler", str(exc))

    def load_schema(self) -> None:
        if not self.cli_bin.exists():
            messagebox.showerror("CLI fehlt", f"Binary nicht gefunden:\n{self.cli_bin}")
            return
        try:
            proc = subprocess.run([str(self.cli_bin), "schema"], cwd=self.repo_dir, capture_output=True, text=True, check=True)
            self.schema_data = json.loads(proc.stdout)
        except Exception as exc:
            messagebox.showerror("Schema-Fehler", str(exc))
            return

        voices = self.schema_data.get("voices", [])
        voice_ids = [v["id"] for v in voices if "id" in v]
        self.voice_combo["values"] = voice_ids
        if voice_ids and self.voice_var.get() not in voice_ids:
            self.voice_var.set(voice_ids[0])
        self._rebuild_voice_params()

        mods = self.schema_data.get("modifiers", [])
        mod_ids = [m["id"] for m in mods if "id" in m]
        self.mod_type_combo["values"] = mod_ids
        if mod_ids and not self.mod_type_var.get():
            self.mod_type_var.set(mod_ids[0])

        if not self.mod_entries and mod_ids:
            self.add_modifier_slot()

        self._append_log(f"[schema] geladen: version={self.schema_data.get('version')} voices={len(voices)} mods={len(mods)}")

    def _find_spec(self, category: str, item_id: str) -> dict | None:
        for item in self.schema_data.get(category, []):
            if item.get("id") == item_id:
                return item
        return None

    def _create_param_control(self, parent: ttk.Widget, p_spec: dict) -> tk.Variable:
        ptype = p_spec.get("type", "float")
        default = p_spec.get("default", 0.0)
        if ptype == "enum":
            var = tk.StringVar(value=str(default))
            opts = p_spec.get("options", [])
            cb = ttk.Combobox(parent, textvariable=var, values=opts, state="readonly", width=16)
            cb.pack(side=tk.RIGHT)
            return var

        var = tk.DoubleVar(value=float(default))
        min_v = float(p_spec.get("min", 0.0))
        max_v = float(p_spec.get("max", 1.0))
        row_right = ttk.Frame(parent)
        row_right.pack(side=tk.RIGHT)
        ttk.Scale(row_right, from_=min_v, to=max_v, variable=var, orient=tk.HORIZONTAL, length=120).pack(side=tk.LEFT, padx=(0, 6))
        ttk.Entry(row_right, textvariable=var, width=8).pack(side=tk.LEFT)
        return var

    def _rebuild_voice_params(self) -> None:
        for child in self.voice_frame.winfo_children():
            child.destroy()
        self.voice_widgets.clear()

        spec = self._find_spec("voices", self.voice_var.get())
        if not spec:
            return
        for p in spec.get("params", []):
            row = ttk.Frame(self.voice_frame)
            row.pack(fill=tk.X, pady=2)
            ttk.Label(row, text=p["name"]).pack(side=tk.LEFT)
            self.voice_widgets[p["name"]] = self._create_param_control(row, p)

    def add_modifier_slot(self) -> None:
        mod_id = self.mod_type_var.get()
        spec = self._find_spec("modifiers", mod_id)
        if not spec:
            return

        idx = len(self.mod_entries) + 1
        card = ttk.LabelFrame(self.mods_container, text=f"#{idx} {spec.get('label', mod_id)} ({mod_id})", padding=6)
        card.pack(fill=tk.X, pady=4)

        param_vars: dict[str, tk.Variable] = {}
        for p in spec.get("params", []):
            row = ttk.Frame(card)
            row.pack(fill=tk.X, pady=2)
            ttk.Label(row, text=p["name"]).pack(side=tk.LEFT)
            param_vars[p["name"]] = self._create_param_control(row, p)

        slot = {"id": mod_id, "card": card, "vars": param_vars}
        ttk.Button(card, text="Remove", command=lambda s=slot: self._remove_modifier_slot(s)).pack(anchor=tk.E, pady=(4, 0))
        self.mod_entries.append(slot)

    def _remove_modifier_slot(self, slot: dict) -> None:
        slot["card"].destroy()
        self.mod_entries = [m for m in self.mod_entries if m is not slot]

    def _collect_job_json(self) -> dict:
        voice_params = {k: v.get() for k, v in self.voice_widgets.items()}
        modifiers = []
        for slot in self.mod_entries:
            modifiers.append({
                "id": slot["id"],
                "params": {k: v.get() for k, v in slot["vars"].items()},
            })
        return {
            "run_id": self.run_id_var.get().strip(),
            "item_count": int(self.item_count_var.get()),
            "voice_id": self.voice_var.get().strip(),
            "voice_params": voice_params,
            "modifiers": modifiers,
        }

    def _handle_cli_result(self, mode: str, proc: subprocess.CompletedProcess) -> None:
        out = (proc.stdout or "") + (("\n" + proc.stderr) if proc.stderr else "")
        self._append_log(out.strip() or f"[exit {proc.returncode}]")
        if mode == "summary" and proc.returncode == 0 and proc.stdout:
            try:
                data = json.loads(proc.stdout)
                if isinstance(data.get("keep_files"), list):
                    self._update_keep_list(data["keep_files"])
            except json.JSONDecodeError:
                pass

    def _start_cli_async(self, mode: str) -> None:
        run_id = self.run_id_var.get().strip()
        if not run_id:
            messagebox.showwarning("Run ID fehlt", "Bitte eine Run ID angeben.")
            return

        if mode == "run":
            job_obj = self._collect_job_json()
            job_path = self.repo_dir / "01_raw" / f"_gui_job_{run_id}.json"
            job_path.parent.mkdir(parents=True, exist_ok=True)
            job_path.write_text(json.dumps(job_obj, indent=2), encoding="utf-8")
            cmd = [str(self.cli_bin), "run", str(job_path)]
        elif mode == "resume":
            cmd = [str(self.cli_bin), "resume", str(self.repo_dir / "01_raw" / run_id)]
        elif mode == "summary":
            cmd = [str(self.cli_bin), "summary", run_id]
        else:
            return

        self._append_log(f"$ {' '.join(cmd)}")

        def worker() -> None:
            proc = subprocess.run(cmd, cwd=self.repo_dir, capture_output=True, text=True)
            self.after(0, lambda p=proc: self._handle_cli_result(mode, p))

        threading.Thread(target=worker, daemon=True).start()


def main() -> None:
    repo_dir = Path(__file__).resolve().parent.parent
    app = SynapsSampleGui(repo_dir)
    app.mainloop()


if __name__ == "__main__":
    main()
