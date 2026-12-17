from pathlib import Path
import shutil
import sys

GUI_PATH = Path("tools/synaps_sample_gui.py")
BACKUP_PATH = Path("tools/synaps_sample_gui.py.bak")

MARKER_START = "# === SYNAPS_DSP_GUI_CONTROLS_START ==="
MARKER_END = "# === SYNAPS_DSP_GUI_CONTROLS_END ==="

INJECT_BLOCK = f"""{MARKER_START}
import tkinter as tk
from tkinter import ttk

SYNAPS_DSP_PARAM_SPECS = {{
    "synaps_drum_voice": [
        ("duration_sec", 0.32, 0.02, 5.0, 0.01),
        ("base_freq_hz", 165.0, 20.0, 2000.0, 1.0),
        ("pitch_env_oct", 1.4, 0.0, 8.0, 0.05),
        ("pitch_decay_ms", 12.0, 0.5, 500.0, 0.5),
        ("amp_decay_ms", 135.0, 2.0, 3000.0, 1.0),
        ("fm_ratio", 2.41, 0.1, 16.0, 0.01),
        ("fm_amount", 1.15, 0.0, 12.0, 0.05),
        ("fm_decay_ms", 38.0, 0.5, 1000.0, 0.5),
        ("noise_mix", 0.24, 0.0, 1.0, 0.01),
        ("noise_decay_ms", 22.0, 0.5, 1000.0, 0.5),
        ("noise_hp_hz", 3200.0, 100.0, 18000.0, 50.0),
        ("filter_cutoff_hz", 6800.0, 80.0, 20000.0, 50.0),
        ("filter_q", 1.4, 0.1, 18.0, 0.05),
        ("drive", 1.5, 0.1, 12.0, 0.05),
        ("gain", 0.82, 0.0, 2.0, 0.01),
        ("humanize_pct", 5.0, 0.0, 50.0, 0.5),
    ],
    "transient_shaper_modifier": [
        ("attack", 0.35, -1.0, 1.0, 0.01),
        ("sustain", 0.05, -1.0, 1.0, 0.01),
        ("fast_ms", 3.0, 0.2, 50.0, 0.2),
        ("slow_ms", 55.0, 10.0, 400.0, 1.0),
        ("dry_wet", 1.0, 0.0, 1.0, 0.01),
    ],
    "wavefolder_modifier": [
        ("fold_gain", 2.1, 0.1, 12.0, 0.05),
        ("post_lp_hz", 8800.0, 120.0, 20000.0, 50.0),
        ("dry_wet", 0.45, 0.0, 1.0, 0.01),
    ],
    "mid_side_width_modifier": [
        ("width", 1.25, 0.0, 3.0, 0.01),
        ("mono_crossover_hz", 140.0, 40.0, 500.0, 1.0),
        ("dry_wet", 1.0, 0.0, 1.0, 0.01),
    ],
}}


def _synaps_locate_job_dict(obj):
    if obj is None:
        return None
    if isinstance(obj, dict):
        if "voice_params" in obj or "modifiers" in obj or "voice_id" in obj:
            return obj
        for v in obj.values():
            found = _synaps_locate_job_dict(v)
            if found is not None:
                return found
    elif isinstance(obj, (list, tuple)):
        for item in obj:
            found = _synaps_locate_job_dict(item)
            if found is not None:
                return found
    return None


def open_synaps_dsp_editor(parent=None, job_container=None):
    root = parent if parent is not None else tk._default_root
    win = tk.Toplevel(root)
    win.title("synapsSAMPLE - DSP Parameter Editor")
    win.geometry("680x560")

    job = _synaps_locate_job_dict(job_container)
    if job is None and root is not None:
        for attr in ("job", "current_job", "job_data", "config", "state"):
            if hasattr(root, attr):
                job = _synaps_locate_job_dict(getattr(root, attr))
                if job is not None:
                    break

    top_bar = ttk.Frame(win, padding=8)
    top_bar.pack(fill="x")

    ttk.Label(top_bar, text="Modul:").pack(side="left")
    module_var = tk.StringVar(value="synaps_drum_voice")
    mod_combo = ttk.Combobox(
        top_bar,
        textvariable=module_var,
        values=list(SYNAPS_DSP_PARAM_SPECS.keys()),
        state="readonly",
        width=28,
    )
    mod_combo.pack(side="left", padx=(6, 12))

    mod_index_var = tk.IntVar(value=0)
    ttk.Label(top_bar, text="Modifier-Slot:").pack(side="left")
    slot_spin = ttk.Spinbox(top_bar, from_=0, to=16, textvariable=mod_index_var, width=5)
    slot_spin.pack(side="left", padx=(6, 12))

    canvas = tk.Canvas(win, highlightthickness=0)
    scrollbar = ttk.Scrollbar(win, orient="vertical", command=canvas.yview)
    form_frame = ttk.Frame(canvas, padding=10)

    form_frame.bind(
        "<Configure>",
        lambda e: canvas.configure(scrollregion=canvas.bbox("all")),
    )
    canvas.create_window((0, 0), window=form_frame, anchor="nw")
    canvas.configure(yscrollcommand=scrollbar.set)

    canvas.pack(side="left", fill="both", expand=True)
    scrollbar.pack(side="right", fill="y")

    entries = {{}}

    def get_current_target_params(mod_id: str):
        if not isinstance(job, dict):
            return None
        if mod_id == "synaps_drum_voice":
            return job.setdefault("voice_params", {{}})
        mods = job.setdefault("modifiers", [])
        idx = max(0, int(mod_index_var.get()))
        while len(mods) <= idx:
            mods.append({{"id": mod_id, "params": {{}}}})
        if not isinstance(mods[idx], dict):
            mods[idx] = {{"id": mod_id, "params": {{}}}}
        mods[idx]["id"] = mod_id
        return mods[idx].setdefault("params", {{}})

    def rebuild_form(*_args):
        for child in form_frame.winfo_children():
            child.destroy()
        entries.clear()

        mod_id = module_var.get()
        specs = SYNAPS_DSP_PARAM_SPECS.get(mod_id, [])
        existing = get_current_target_params(mod_id) or {{}}

        for row_idx, (name, default_val, min_val, max_val, step_val) in enumerate(specs):
            cur_val = existing.get(name, default_val)
            ttk.Label(form_frame, text=name, width=22).grid(row=row_idx, column=0, sticky="w", pady=3)

            var = tk.DoubleVar(value=float(cur_val))
            spin = ttk.Spinbox(
                form_frame,
                from_=min_val,
                to=max_val,
                increment=step_val,
                textvariable=var,
                width=12,
            )
            spin.grid(row=row_idx, column=1, sticky="w", padx=6, pady=3)

            scale = ttk.Scale(
                form_frame,
                from_=min_val,
                to=max_val,
                variable=var,
                orient="horizontal",
                length=220,
            )
            scale.grid(row=row_idx, column=2, sticky="ew", padx=6, pady=3)

            ttk.Label(form_frame, text=f"[{{min_val}} .. {{max_val}}]").grid(
                row=row_idx, column=3, sticky="w", padx=4, pady=3
            )
            entries[name] = (var, default_val)

    def apply_to_job():
        mod_id = module_var.get()
        target_params = get_current_target_params(mod_id)
        if target_params is None:
            return
        for name, (var, _default_val) in entries.items():
            val = float(var.get())
            if abs(val - round(val)) < 1e-9 and name in ("noise_hp_hz", "filter_cutoff_hz", "post_lp_hz", "mono_crossover_hz"):
                target_params[name] = float(round(val))
            else:
                target_params[name] = round(val, 6)
        if root is not None:
            for hook in ("refresh_ui", "refresh_view", "sync_from_job", "update_preview", "render_job_json"):
                if hasattr(root, hook) and callable(getattr(root, hook)):
                    try:
                        getattr(root, hook)()
                    except Exception:
                        pass

    def reset_defaults():
        for name, (var, default_val) in entries.items():
            var.set(float(default_val))
        apply_to_job()

    btn_bar = ttk.Frame(win, padding=8)
    btn_bar.pack(side="bottom", fill="x")
    ttk.Button(btn_bar, text="Defaults laden", command=reset_defaults).pack(side="left", padx=4)
    ttk.Button(btn_bar, text="In Job übernehmen", command=apply_to_job).pack(side="right", padx=4)

    module_var.trace_add("write", rebuild_form)
    mod_index_var.trace_add("write", rebuild_form)
    rebuild_form()
    return win


def _synaps_install_toolbar_button():
    root = getattr(tk, "_default_root", None)
    if root is None:
        root.after(250, _synaps_install_toolbar_button) if hasattr(root, "after") else None
        return
    if getattr(root, "_synaps_dsp_btn_added", False):
        return
    setattr(root, "_synaps_dsp_btn_added", True)
    btn = ttk.Button(root, text="DSP Parameter", command=lambda: open_synaps_dsp_editor(root))
    btn.pack(side="top", anchor="ne", padx=8, pady=4)


try:
    if hasattr(tk, "Tk") and getattr(tk, "_default_root", None) is not None:
        _synaps_install_toolbar_button()
except Exception:
    pass
{MARKER_END}
"""


def main():
    if not GUI_PATH.exists():
        print(f"Fehler: {GUI_PATH} nicht gefunden.", file=sys.stderr)
        sys.exit(1)

    if not BACKUP_PATH.exists():
        shutil.copy2(GUI_PATH, BACKUP_PATH)
        print(f"Backup erstellt: {BACKUP_PATH}")

    src = GUI_PATH.read_text(encoding="utf-8")
    if MARKER_START in src and MARKER_END in src:
        pre = src.split(MARKER_START, 1)[0]
        post = src.split(MARKER_END, 1)[1]
        new_src = pre + INJECT_BLOCK + post
    else:
        new_src = src.rstrip() + "\n\n" + INJECT_BLOCK

    GUI_PATH.write_text(new_src, encoding="utf-8")
    print(f"Aktualisiert: {GUI_PATH} (Voice + 3 Modifier integriert)")


if __name__ == "__main__":
    main()
