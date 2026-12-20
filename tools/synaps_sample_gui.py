#!/usr/bin/env python3
"""Lokales Steuer-GUI fuer synapsSAMPLE mit klickbarer Tastatur und CLI-Runner."""
from __future__ import annotations


import math
import shutil
import struct
import tempfile
import wave
import datetime as dt
import json
import re
import subprocess
import threading
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox, scrolledtext, ttk


NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]
SHARPS = {1, 3, 6, 8, 10}


def midi_to_name(midi: int) -> str:
    octave = (midi // 12) - 1
    return f"{NOTE_NAMES[midi % 12]}{octave}"


DSP_MODULES_DIR = Path("/home/cyrano/data/cloud.local.lan/3CODE/apps/synapsDSP/modules")
DRUM_VOICE_PRIORITY = ("deep_kick", "deep_hat", "deep_perc", "deep_sub")

def _discover_dsp_modules(modules_dir: Path = DSP_MODULES_DIR) -> list[str]:
    names = set()
    if modules_dir.is_dir():
        for bundle in modules_dir.glob("*.synapsdsp"):
            name = bundle.stem
            if (bundle / f"lib{name}.so").exists() or (bundle / "bin" / "linux_x86_64" / f"lib{name}.so").exists():
                names.add(name)
    specs = globals().get("SYNAPS_DSP_PARAM_SPECS")
    if isinstance(specs, dict):
        names.update(specs.keys())
    ordered = [n for n in DRUM_VOICE_PRIORITY if n in names]
    ordered.extend(sorted(n for n in names if n not in ordered))
    return ordered or list(DRUM_VOICE_PRIORITY)

DSP_MODULES_DIR = Path("/home/cyrano/data/cloud.local.lan/3CODE/apps/synapsDSP/modules")

def load_dsp_catalog(modules_dir: Path = DSP_MODULES_DIR) -> dict[str, dict]:
    catalog: dict[str, dict] = {}
    if not modules_dir.is_dir():
        return catalog
    for bundle in sorted(modules_dir.glob("*.synapsdsp")):
        name = bundle.stem
        manifest = {}
        mf = bundle / "manifest.json"
        if mf.exists():
            try:
                manifest = json.loads(mf.read_text(encoding="utf-8"))
            except Exception:
                manifest = {}
        presets = {}
        pdir = bundle / "presets"
        if pdir.is_dir():
            for pf in sorted(pdir.glob("*.json")):
                try:
                    presets[pf.stem] = json.loads(pf.read_text(encoding="utf-8"))
                except Exception:
                    pass
        kind = str(manifest.get("kind") or manifest.get("role") or manifest.get("category") or "synthesizer").lower()
        params = manifest.get("params") or manifest.get("parameters") or []
        catalog[name] = {
            "name": name,
            "kind": kind,
            "bundle": str(bundle),
            "manifest": manifest,
            "params": params,
            "presets": presets,
        }
    return catalog

def dsp_sources(catalog: dict[str, dict]) -> list[str]:
    return [k for k, v in catalog.items() if v.get("kind") != "effect"]

def dsp_effects(catalog: dict[str, dict]) -> list[str]:
    return [k for k, v in catalog.items() if v.get("kind") == "effect"]

# === SYNAPS_DSP_CATALOG_WIRING_START ===
DSP_MODULES_DIR = Path("/home/cyrano/data/cloud.local.lan/3CODE/apps/synapsDSP/modules")

def _load_json_safe(path: Path) -> dict:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
        return data if isinstance(data, dict) else {}
    except Exception:
        return {}

def load_dsp_catalog(modules_dir: Path = DSP_MODULES_DIR) -> dict[str, dict]:
    catalog: dict[str, dict] = {}
    if not modules_dir.is_dir():
        return catalog
    for bundle in sorted(modules_dir.glob("*.synapsdsp")):
        name = bundle.stem
        manifest = _load_json_safe(bundle / "manifest.json")
        kind = str(
            manifest.get("kind")
            or manifest.get("role")
            or manifest.get("type")
            or manifest.get("category")
            or ("effect" if name.startswith(("chain_", "tape_", "stereo_delay", "cloud_reverb", "sub_pump_duck")) else "synthesizer")
        ).lower()
        raw_params = manifest.get("params") or manifest.get("parameters") or []
        params: list[dict] = []
        if isinstance(raw_params, dict):
            for k, v in raw_params.items():
                if isinstance(v, dict):
                    params.append({"name": k, "default": v.get("default", 0.0), "min": v.get("min", 0.0), "max": v.get("max", 1.0)})
                else:
                    params.append({"name": k, "default": v, "min": 0.0, "max": 1.0})
        elif isinstance(raw_params, list):
            for item in raw_params:
                if isinstance(item, dict) and "name" in item:
                    params.append({
                        "name": str(item["name"]),
                        "default": item.get("default", 0.0),
                        "min": item.get("min", 0.0),
                        "max": item.get("max", 1.0),
                    })
        presets: dict[str, dict] = {}
        pdir = bundle / "presets"
        if pdir.is_dir():
            for pf in sorted(pdir.glob("*.json")):
                presets[pf.stem] = _load_json_safe(pf)
        so_ok = (bundle / f"lib{name}.so").exists() or (bundle / "bin" / "linux_x86_64" / f"lib{name}.so").exists()
        catalog[name] = {
            "name": name,
            "kind": kind,
            "bundle": str(bundle),
            "so_ok": so_ok,
            "params": params,
            "presets": presets,
        }
    return catalog
# === SYNAPS_DSP_CATALOG_WIRING_END ===

class SynapsSampleGUI(tk.Tk):
    def __init__(self, project_dir: Path) -> None:
        super().__init__()
        self.project_dir = project_dir
        self.config_dir = project_dir / "config"
        self.config_dir.mkdir(parents=True, exist_ok=True)

        self.title("synapsLABS // synapsSAMPLE Studio Control")
        self.geometry("1120x820")
        self.minsize(960, 700)

        self.bg_main = "#0b0f17"
        self.bg_panel = "#121926"
        self.bg_input = "#090d14"
        self.fg_text = "#e6edf7"
        self.fg_muted = "#8b9bb4"
        self.accent_cyan = "#00d4ff"
        self.accent_mag = "#ff2e93"
        self.accent_amber = "#ffb020"
        self.border_col = "#243247"

        self.configure(bg=self.bg_main)
        self._init_styles()

        # MIDI-Bereich C1 (24) bis C5 (72)
        self.midi_start = 24
        self.midi_end = 72
        self.selected_notes: list[int] = [36, 40, 43, 48, 55, 60]
        self.key_canvas_items: dict[int, int] = {}
        self.key_label_items: dict[int, int] = {}

        self._init_vars()
        if not hasattr(self, "dsp_catalog"):
            self.dsp_catalog = load_dsp_catalog()
        if not hasattr(self, "dsp_sources"):
            self.dsp_sources = [k for k, v in self.dsp_catalog.items() if v.get("kind") != "effect"] or ["deep_kick"]
        if not hasattr(self, "dsp_effects"):
            self.dsp_effects = [k for k, v in self.dsp_catalog.items() if v.get("kind") == "effect"]
        if not hasattr(self, "dsp_preset_var"):
            self.dsp_preset_var = tk.StringVar(value="")
        if not hasattr(self, "dsp_param_vars"):
            self.dsp_param_vars = {}
        if not hasattr(self, "dsp_chain"):
            self.dsp_chain = []
        if not hasattr(self, "dsp_chain_slot_preset_var"):
            self.dsp_chain_slot_preset_var = tk.StringVar(value="")
        if not hasattr(self, "dsp_chain_param_vars"):
            self.dsp_chain_param_vars = {}
        if not hasattr(self, "_dsp_chain_selected_idx"):
            self._dsp_chain_selected_idx = None
        if not hasattr(self, "dsp_chain_effect_var"):
            self.dsp_chain_effect_var = tk.StringVar(value=self.dsp_effects[0] if self.dsp_effects else "")
        self._build_ui()
        self._draw_keyboard()
        self._refresh_keyboard_highlights()
        self._append_log(f"Projektverzeichnis: {self.project_dir}")

    def _init_styles(self) -> None:
        style = ttk.Style(self)
        try:
            style.theme_use("clam")
        except tk.TclError:
            pass

        style.configure(".", background=self.bg_main, foreground=self.fg_text, bordercolor=self.border_col)
        style.configure("TFrame", background=self.bg_main)
        style.configure("Panel.TFrame", background=self.bg_panel, relief="flat")
        style.configure("TLabel", background=self.bg_panel, foreground=self.fg_text, font=("DejaVu Sans", 9))
        style.configure("Muted.TLabel", background=self.bg_panel, foreground=self.fg_muted, font=("DejaVu Sans", 8))
        style.configure("Header.TLabel", background=self.bg_main, foreground=self.accent_cyan, font=("DejaVu Sans", 13, "bold"))
        style.configure("TLabelframe", background=self.bg_panel, foreground=self.accent_cyan, borderwidth=1, relief="solid")
        style.configure("TLabelframe.Label", background=self.bg_panel, foreground=self.accent_cyan, font=("DejaVu Sans", 9, "bold"))

        style.configure("TEntry", fieldbackground=self.bg_input, foreground=self.fg_text, insertcolor=self.accent_cyan)
        style.configure("TCombobox", fieldbackground=self.bg_input, foreground=self.fg_text, arrowcolor=self.accent_cyan)
        style.map("TCombobox", fieldbackground=[("readonly", self.bg_input)], foreground=[("readonly", self.fg_text)])

        style.configure("TButton", background="#1a2538", foreground=self.fg_text, borderwidth=1, padding=(8, 4))
        style.map("TButton", background=[("active", "#24344f")])

        style.configure("Accent.TButton", background="#0c4a6e", foreground="#ffffff", borderwidth=1, padding=(10, 5))
        style.map("Accent.TButton", background=[("active", "#0369a1")])

        style.configure("Mag.TButton", background="#500724", foreground="#ffffff", borderwidth=1, padding=(10, 5))
        style.map("Mag.TButton", background=[("active", "#831843")])

    def _init_vars(self) -> None:
        today = dt.date.today().isoformat()
        self.cli_path_var = tk.StringVar(value=str(self.project_dir / "build" / "synapssample_cli"))
        self.job_file_var = tk.StringVar(value="config/gui_job.json")
        self.proc_cfg_var = tk.StringVar(value="config/example_proc.json")
        self.export_cfg_var = tk.StringVar(value="config/gui_export.json")

        self.run_id_var = tk.StringVar(value=f"{today}_gui-session_r01")
        self.output_root_var = tk.StringVar(value="./01_raw")
        self.proc_root_var = tk.StringVar(value="./02_processed")
        self.export_root_var = tk.StringVar(value="./04_exports")
        self.pack_id_var = tk.StringVar(value=f"{today}_gui-session_r01_p01")

        self.seed_var = tk.StringVar(value="4201")
        self.seed_mode_var = tk.StringVar(value="per_step")
        self.item_count_var = tk.StringVar(value="6")
        self.abort_on_error_var = tk.BooleanVar(value=False)

        self.voice_id_var = tk.StringVar(value="synapsdsp_voice")
        self.duration_sec_var = tk.StringVar(value="0.35")
        self.start_freq_var = tk.StringVar(value="110.0")
        self.end_freq_var = tk.StringVar(value="45.0")
        self.gain_var = tk.StringVar(value="0.72")
        self.dsp_catalog = load_dsp_catalog()
        self.source_mode_var = tk.StringVar(value="dsp")
        self.dsp_source_names = dsp_sources(self.dsp_catalog)
        self.dsp_effect_names = dsp_effects(self.dsp_catalog)
        self.dsp_chain = []
        self.dsp_module_var = tk.StringVar(value="deep_sub")
        self.dsp_note_var = tk.StringVar(value="36")
        self.dsp_velocity_var = tk.StringVar(value="115")

        # Hardware Capture Parameter
        self.midi_port_var = tk.StringVar(value="")
        self.midi_channel_var = tk.StringVar(value="1")
        self.midi_note_var = tk.StringVar(value="60")
        self.midi_velocity_var = tk.StringVar(value="100")
        self.note_gate_ms_var = tk.StringVar(value="120")
        self.alsa_device_var = tk.StringVar(value="")
        self.capture_sec_var = tk.StringVar(value="0.60")
        self.dry_run_fallback_var = tk.BooleanVar(value=True)

        # Audio Format
        self.sample_rate_var = tk.StringVar(value="48000")
        self.channels_var = tk.StringVar(value="2")

        # Modifier
        self.mod_id_var = tk.StringVar(value="none")
        self.mod_drive_var = tk.StringVar(value="1.5")
        self.dry_wet_var = tk.StringVar(value="0.75")
        self.delay_time_ms_var = tk.StringVar(value="240.0")
        self.feedback_var = tk.StringVar(value="0.35")
        self.dsp_mod_name_var = tk.StringVar(value="stereo_delay")
        self.damping_var = tk.StringVar(value="0.40")
        self.mix_var = tk.StringVar(value="0.25")
        self.mod_dry_wet_var = tk.StringVar(value="0.75")

        # Sweep
        self.sweep_enabled_var = tk.BooleanVar(value=True)
        self.sweep_mode_var = tk.StringVar(value="values")  # values | range
        self.sweep_target_var = tk.StringVar(value="voice_params.start_freq_hz")
        self.sweep_values_var = tk.StringVar(value="36, 40, 43, 48, 55, 60")
        self.sweep_start_var = tk.StringVar(value="110.0")
        self.sweep_step_var = tk.StringVar(value="18.0")
        self.sweep_count_var = tk.StringVar(value="6")

        # Export Targets
        self.target_mpc_var = tk.BooleanVar(value=True)
        self.target_ableton_var = tk.BooleanVar(value=True)
        self.mpc_max_len_var = tk.StringVar(value="48")
        self.key_range_var = tk.StringVar(value="C1..C4")
        self.root_note_var = tk.StringVar(value="C2")

        self.selected_notes_summary_var = tk.StringVar(value="")

    def _build_ui(self) -> None:
        top_bar = ttk.Frame(self)
        top_bar.pack(fill="x", padx=12, pady=(10, 6))
        ttk.Label(top_bar, text="synapsLABS // synapsSAMPLE Studio Control", style="Header.TLabel").pack(side="left")
        ttk.Label(top_bar, text="C1-C5 Key Selector · Sweep & Seed · Capture · CLI Runner", style="Muted.TLabel").pack(side="right", pady=4)

        # Hauptbereich mit Scroll-Faehigkeit ueber zwei Spalten
        main_grid = ttk.Frame(self)
        main_grid.pack(fill="both", expand=True, padx=12, pady=4)
        main_grid.columnconfigure(0, weight=1)
        main_grid.columnconfigure(1, weight=1)

        left_col = ttk.Frame(main_grid)
        left_col.grid(row=0, column=0, sticky="nsew", padx=(0, 6))

        right_col = ttk.Frame(main_grid)
        right_col.grid(row=0, column=1, sticky="nsew", padx=(6, 0))

        # --- Linke Spalte: Run, Voice & Capture ---
        run_box = ttk.LabelFrame(left_col, text="Run & Seed", padding=8)
        run_box.pack(fill="x", pady=(0, 8))
        self._add_labeled_entry(run_box, "Run ID", self.run_id_var, 0)
        self._add_labeled_entry(run_box, "Pack ID", self.pack_id_var, 1)
        self._add_labeled_entry(run_box, "Raw Output", self.output_root_var, 2)
        self._add_labeled_entry(run_box, "Seed", self.seed_var, 3)

        ttk.Label(run_box, text="Seed Mode").grid(row=4, column=0, sticky="w", pady=2)
        ttk.Combobox(
            run_box,
            textvariable=self.seed_mode_var,
            values=["fixed", "per_step", "per_render"],
            state="readonly",
            width=18,
        ).grid(row=4, column=1, sticky="w", pady=2)

        self._add_labeled_entry(run_box, "Item Count", self.item_count_var, 5)
        self._add_labeled_entry(run_box, "Sample Rate / Ch", self.sample_rate_var, 6)
        ttk.Entry(run_box, textvariable=self.channels_var, width=6).grid(row=6, column=2, sticky="w", padx=2)
        ttk.Checkbutton(run_box, text="Abort on Error", variable=self.abort_on_error_var).grid(row=7, column=1, sticky="w", pady=2)

        voice_box = ttk.LabelFrame(left_col, text="Source", padding=8)
        voice_box.pack(fill="x", pady=(0, 8))

        mode_bar = ttk.Frame(voice_box)
        mode_bar.grid(row=0, column=0, columnspan=3, sticky="ew", pady=(0, 6))
        ttk.Radiobutton(mode_bar, text="Intern (synapsDSP)", variable=self.source_mode_var, value="dsp", command=self._on_source_mode_changed).pack(side="left", padx=(0, 12))
        ttk.Radiobutton(mode_bar, text="Extern (Hardware Capture)", variable=self.source_mode_var, value="hardware", command=self._on_source_mode_changed).pack(side="left")

        self.dsp_source_frame = ttk.LabelFrame(voice_box, text="Intern: synapsDSP", padding=6)
        self.dsp_source_frame.grid(row=1, column=0, columnspan=3, sticky="ew", pady=(0, 6))
        self.dsp_source_frame.columnconfigure(1, weight=1)

        dsp_choices = getattr(self, "dsp_sources", None) or _discover_dsp_modules()
        ttk.Label(self.dsp_source_frame, text="DSP Module").grid(row=0, column=0, sticky="w", pady=2)
        self.dsp_module_combo = ttk.Combobox(self.dsp_source_frame, textvariable=self.dsp_module_var, values=dsp_choices, width=24)
        self.dsp_module_combo.grid(row=0, column=1, columnspan=2, sticky="ew", pady=2)
        if self.dsp_module_var.get() not in dsp_choices and dsp_choices:
            self.dsp_module_var.set("deep_kick" if "deep_kick" in dsp_choices else dsp_choices[0])

        ttk.Label(self.dsp_source_frame, text="Preset").grid(row=1, column=0, sticky="w", pady=2)
        self.dsp_preset_combo = ttk.Combobox(self.dsp_source_frame, textvariable=self.dsp_preset_var, values=[], width=24)
        self.dsp_preset_combo.grid(row=1, column=1, columnspan=2, sticky="ew", pady=2)
        self.dsp_preset_combo.bind("<<ComboboxSelected>>", self._apply_selected_dsp_preset)

        self._add_labeled_entry(self.dsp_source_frame, "Duration (s)", self.duration_sec_var, 2)
        self._add_labeled_entry(self.dsp_source_frame, "DSP Note", self.dsp_note_var, 3)
        self._add_labeled_entry(self.dsp_source_frame, "DSP Vel", self.dsp_velocity_var, 4)

        self.dsp_params_frame = ttk.LabelFrame(self.dsp_source_frame, text="Engine Params", padding=4)
        self.dsp_params_frame.grid(row=5, column=0, columnspan=3, sticky="ew", pady=(4, 0))

        self.hw_capture_frame = ttk.LabelFrame(voice_box, text="Extern: Hardware Capture", padding=6)
        self.hw_capture_frame.grid(row=2, column=0, columnspan=3, sticky="ew")
        self.hw_capture_frame.columnconfigure(1, weight=1)

        self._add_labeled_entry(self.hw_capture_frame, "ALSA Device", self.alsa_device_var, 0)
        self._add_labeled_entry(self.hw_capture_frame, "MIDI Port", self.midi_port_var, 1)
        self._add_labeled_entry(self.hw_capture_frame, "MIDI Note / Gate ms", self.midi_note_var, 2)
        ttk.Entry(self.hw_capture_frame, textvariable=self.note_gate_ms_var, width=10).grid(row=2, column=2, sticky="w", padx=4)
        ttk.Checkbutton(self.hw_capture_frame, text="Dry-Run Fallback", variable=self.dry_run_fallback_var).grid(row=3, column=1, sticky="w", pady=2)

        mod_box = ttk.LabelFrame(right_col, text="FX Chain & Modifier", padding=8)
        mod_box.pack(fill="x", pady=(0, 8))
        mod_box.columnconfigure(1, weight=1)

        effect_choices = ["none"] + (getattr(self, "dsp_effects", None) or [])

        chain_bar = ttk.Frame(mod_box)
        chain_bar.grid(row=0, column=0, columnspan=3, sticky="ew", pady=(6, 2))
        ttk.Combobox(chain_bar, textvariable=self.dsp_chain_effect_var, values=getattr(self, "dsp_effects", None) or [], width=18).pack(side="left", padx=(0, 4))
        ttk.Button(chain_bar, text="+", width=3, command=self._chain_add).pack(side="left", padx=1)
        ttk.Button(chain_bar, text="-", width=3, command=self._chain_remove).pack(side="left", padx=1)
        ttk.Button(chain_bar, text="↑", width=3, command=lambda: self._chain_move(-1)).pack(side="left", padx=1)
        ttk.Button(chain_bar, text="↓", width=3, command=lambda: self._chain_move(1)).pack(side="left", padx=1)

        self.dsp_chain_listbox = tk.Listbox(mod_box, height=4)
        self.dsp_chain_listbox.grid(row=1, column=0, columnspan=3, sticky="ew", pady=(2, 0))
        self.dsp_chain_listbox.bind("<<ListboxSelect>>", self._chain_on_select)
        slot_bar = ttk.Frame(mod_box)
        slot_bar.grid(row=2, column=0, columnspan=3, sticky="ew", pady=(4, 2))
        ttk.Label(slot_bar, text="Slot Preset").pack(side="left", padx=(0, 4))
        self.dsp_chain_slot_preset_combo = ttk.Combobox(slot_bar, textvariable=self.dsp_chain_slot_preset_var, values=[], width=20)
        self.dsp_chain_slot_preset_combo.pack(side="left", fill="x", expand=True)
        self.dsp_chain_slot_preset_combo.bind("<<ComboboxSelected>>", self._chain_apply_slot_preset)
        self.dsp_chain_params_frame = ttk.LabelFrame(mod_box, text="Slot Params", padding=4)
        self.dsp_chain_params_frame.grid(row=3, column=0, columnspan=3, sticky="ew", pady=(2, 0))

        self.dsp_module_var.trace_add("write", self._refresh_dsp_presets_and_params)
        self._refresh_dsp_presets_and_params()
        self._on_source_mode_changed()

        sweep_box = ttk.LabelFrame(right_col, text="Parameter Sweep", padding=8)
        sweep_box.pack(fill="x", pady=(0, 8))
        ttk.Checkbutton(sweep_box, text="Sweep aktiv", variable=self.sweep_enabled_var).grid(row=0, column=0, sticky="w", pady=2)
        ttk.Combobox(
            sweep_box,
            textvariable=self.sweep_mode_var,
            values=["values", "range"],
            state="readonly",
            width=12,
        ).grid(row=0, column=1, sticky="w", pady=2)

        self._add_labeled_entry(sweep_box, "Sweep Target", self.sweep_target_var, 1)
        self._add_labeled_entry(sweep_box, "Values (Liste)", self.sweep_values_var, 2)
        self._add_labeled_entry(sweep_box, "Start / Step / N", self.sweep_start_var, 3)
        ttk.Entry(sweep_box, textvariable=self.sweep_step_var, width=8).grid(row=3, column=2, sticky="w", padx=2)
        ttk.Entry(sweep_box, textvariable=self.sweep_count_var, width=6).grid(row=3, column=3, sticky="w", padx=2)

        exp_box = ttk.LabelFrame(right_col, text="Post & Export Targets", padding=8)
        exp_box.pack(fill="x", pady=(0, 8))
        self._add_labeled_entry(exp_box, "Job JSON", self.job_file_var, 0)
        self._add_labeled_entry(exp_box, "Post Config", self.proc_cfg_var, 1)
        self._add_labeled_entry(exp_box, "Export Config", self.export_cfg_var, 2)
        self._add_labeled_entry(exp_box, "MPC Max Len", self.mpc_max_len_var, 3)
        ttk.Checkbutton(exp_box, text="MPC X", variable=self.target_mpc_var).grid(row=4, column=1, sticky="w", pady=2)
        ttk.Checkbutton(exp_box, text="Ableton Live", variable=self.target_ableton_var).grid(row=4, column=2, sticky="w", pady=2)
        self._add_labeled_entry(exp_box, "Key Range / Root", self.key_range_var, 5)
        ttk.Entry(exp_box, textvariable=self.root_note_var, width=8).grid(row=5, column=2, sticky="w", padx=2)

        # --- Klickbare Tastatur (C1..C5) ---
        kb_box = ttk.LabelFrame(self, text="Klickbare Tastatur (C1 - C5) fuer Key-Range & Sweep-Noten", padding=8)
        kb_box.pack(fill="x", padx=12, pady=(4, 6))

        kb_ctrl = ttk.Frame(kb_box)
        kb_ctrl.pack(fill="x", pady=(0, 6))
        ttk.Button(kb_ctrl, text="Auswahl -> Sweep Values", command=self.apply_keys_to_sweep_values).pack(side="left", padx=(0, 6))
        ttk.Button(kb_ctrl, text="Min..Max -> Range Sweep", command=self.apply_keys_to_range_sweep).pack(side="left", padx=(0, 6))
        ttk.Button(kb_ctrl, text="Auswahl -> Key Range & Root", command=self.apply_keys_to_key_range_and_root).pack(side="left", padx=(0, 6))
        ttk.Button(kb_ctrl, text="Alle loeschen", command=self.clear_keys).pack(side="left", padx=(0, 6))
        ttk.Label(kb_ctrl, textvariable=self.selected_notes_summary_var, style="Muted.TLabel").pack(side="right")

        self.kb_canvas = tk.Canvas(kb_box, height=118, bg=self.bg_input, highlightthickness=1, highlightbackground=self.border_col)
        self.kb_canvas.pack(fill="x")
        self.kb_canvas.bind("<Button-1>", self._on_keyboard_click)

        # --- Aktionsleiste ---
        action_bar = ttk.Frame(self)
        action_bar.pack(fill="x", padx=12, pady=(4, 6))
        ttk.Button(action_bar, text="Job laden", command=self.load_job_config).pack(side="left", padx=(0, 6))
        ttk.Button(action_bar, text="JSON speichern", style="Accent.TButton", command=self.save_configs).pack(side="left", padx=(0, 6))
        ttk.Button(action_bar, text="Neue Run-ID", command=self.bump_run_id).pack(side="left", padx=(0, 6))
        ttk.Button(action_bar, text="CLI: run", style="Accent.TButton", command=lambda: self.run_cli_stage("run")).pack(side="left", padx=(0, 6))
        ttk.Button(action_bar, text="CLI: resume", command=lambda: self.run_cli_stage("resume")).pack(side="left", padx=(0, 6))
        ttk.Button(action_bar, text="CLI: post", command=lambda: self.run_cli_stage("post")).pack(side="left", padx=(0, 6))
        ttk.Button(action_bar, text="CLI: export", command=lambda: self.run_cli_stage("export")).pack(side="left", padx=(0, 6))
        ttk.Button(action_bar, text="Pipeline: run -> post -> export", style="Mag.TButton", command=self.run_full_pipeline).pack(side="left", padx=(0, 6))
        ttk.Button(action_bar, text="Log leeren", command=self._clear_log).pack(side="right")

        # --- Log-Konsole ---
        log_box = ttk.LabelFrame(self, text="Live-Log", padding=6)
        log_box.pack(fill="both", expand=True, padx=12, pady=(0, 10))
        self.log_widget = scrolledtext.ScrolledText(
            log_box,
            height=10,
            bg=self.bg_input,
            fg=self.fg_text,
            insertbackground=self.accent_cyan,
            font=("DejaVu Sans Mono", 9),
            relief="flat",
        )
        self.log_widget.pack(fill="both", expand=True)

    def _add_labeled_entry(self, parent: ttk.LabelFrame, label: str, var: tk.StringVar, row: int) -> None:
        ttk.Label(parent, text=label).grid(row=row, column=0, sticky="w", pady=2, padx=(0, 8))
        ttk.Entry(parent, textvariable=var, width=26).grid(row=row, column=1, sticky="w", pady=2)

    def _draw_keyboard(self) -> None:
        self.kb_canvas.delete("all")
        self.key_canvas_items.clear()
        self.key_label_items.clear()

        white_notes = [m for m in range(self.midi_start, self.midi_end + 1) if (m % 12) not in SHARPS]
        canvas_w = max(860, self.kb_canvas.winfo_reqwidth())
        w_width = canvas_w / max(1, len(white_notes))
        w_height = 112.0
        b_width = w_width * 0.62
        b_height = w_height * 0.62

        white_x_map: dict[int, float] = {}
        for idx, midi in enumerate(white_notes):
            x0 = idx * w_width
            x1 = x0 + w_width - 1.0
            white_x_map[midi] = x0
            rect_id = self.kb_canvas.create_rectangle(x0, 2.0, x1, w_height, fill="#dbe4f0", outline="#1e293b", width=1)
            self.key_canvas_items[midi] = rect_id
            if (midi % 12) == 0:
                lbl_id = self.kb_canvas.create_text(
                    (x0 + x1) * 0.5,
                    w_height - 12.0,
                    text=midi_to_name(midi),
                    fill="#0f172a",
                    font=("DejaVu Sans Mono", 8, "bold"),
                )
                self.key_label_items[midi] = lbl_id

        for midi in range(self.midi_start, self.midi_end + 1):
            if (midi % 12) in SHARPS:
                prev_white = midi - 1
                while prev_white >= self.midi_start and (prev_white % 12) in SHARPS:
                    prev_white -= 1
                if prev_white in white_x_map:
                    bx_center = white_x_map[prev_white] + w_width
                    x0 = bx_center - (b_width * 0.5)
                    x1 = bx_center + (b_width * 0.5)
                    rect_id = self.kb_canvas.create_rectangle(x0, 2.0, x1, b_height, fill="#0f172a", outline="#334155", width=1)
                    self.key_canvas_items[midi] = rect_id

    def _refresh_keyboard_highlights(self) -> None:
        selected_set = set(self.selected_notes)
        for midi, item_id in self.key_canvas_items.items():
            is_sharp = (midi % 12) in SHARPS
            if midi in selected_set:
                fill = self.accent_mag if is_sharp else self.accent_cyan
            else:
                fill = "#0f172a" if is_sharp else "#dbe4f0"
            self.kb_canvas.itemconfigure(item_id, fill=fill)

        if self.selected_notes:
            names = [f"{midi_to_name(m)}({m})" for m in self.selected_notes]
            low_m = min(self.selected_notes)
            high_m = max(self.selected_notes)
            summary = f"Keys ({len(self.selected_notes)}): {', '.join(names[:8])}{'...' if len(names) > 8 else ''} | Span: {midi_to_name(low_m)}..{midi_to_name(high_m)}"
        else:
            summary = "Keine Tasten gewaehlt"
        self.selected_notes_summary_var.set(summary)

    def _on_keyboard_click(self, event: tk.Event) -> None:
        overlapping = self.kb_canvas.find_overlapping(event.x - 1, event.y - 1, event.x + 1, event.y + 1)
        clicked_midi: int | None = None
        # Schwarze Tasten liegen im Z-Order oben; bevorzugen wenn getroffen
        for obj_id in reversed(overlapping):
            for midi, item_id in self.key_canvas_items.items():
                if item_id == obj_id and (midi % 12) in SHARPS:
                    clicked_midi = midi
                    break
            if clicked_midi is not None:
                break
        if clicked_midi is None:
            for obj_id in reversed(overlapping):
                for midi, item_id in self.key_canvas_items.items():
                    if item_id == obj_id:
                        clicked_midi = midi
                        break
                if clicked_midi is not None:
                    break

        if clicked_midi is None:
            return

        if clicked_midi in self.selected_notes:
            self.selected_notes.remove(clicked_midi)
        else:
            self.selected_notes.append(clicked_midi)
            self.selected_notes.sort()

        if self.voice_id_var.get() == "hardware_capture_voice":
            self.midi_note_var.set(str(clicked_midi))

        self._refresh_keyboard_highlights()
        if 'clicked_midi' in locals():
            if 'clicked_midi' in locals():
                _synaps_play_preview(int(clicked_midi), self)

    def apply_keys_to_key_range_and_root(self) -> None:
        if not self.selected_notes:
            messagebox.showwarning("Tastatur", "Bitte zuerst mindestens eine Taste anklicken.")
            return
        low_m = min(self.selected_notes)
        high_m = max(self.selected_notes)
        root_m = self.selected_notes[0]
        kr_str = f"{midi_to_name(low_m)}..{midi_to_name(high_m)}"
        rn_str = midi_to_name(root_m)
        self.key_range_var.set(kr_str)
        self.root_note_var.set(rn_str)
        self._append_log(f"Key Range & Root aus Tastatur gesetzt: key_range={kr_str}, root_note={rn_str}")

    def clear_keys(self) -> None:
        self.selected_notes.clear()
        self._refresh_keyboard_highlights()

    def apply_keys_to_sweep_values(self) -> None:
        if not self.selected_notes:
            messagebox.showwarning("Tastatur", "Bitte zuerst mindestens eine Taste anklicken.")
            return
        self.sweep_enabled_var.set(True)
        self.sweep_mode_var.set("values")
        if self.voice_id_var.get() == "hardware_capture_voice" and self.sweep_target_var.get() == "voice_params.start_freq_hz":
            self.sweep_target_var.set("voice_params.midi_note")
        self.sweep_values_var.set(", ".join(str(m) for m in self.selected_notes))
        self.item_count_var.set(str(len(self.selected_notes)))
        self._append_log(f"Sweep-Values aus Tastatur gesetzt: {self.selected_notes}")

    def apply_keys_to_range_sweep(self) -> None:
        if not self.selected_notes:
            messagebox.showwarning("Tastatur", "Bitte zuerst mindestens eine Taste anklicken.")
            return
        low_m = min(self.selected_notes)
        high_m = max(self.selected_notes)
        count = max(1, high_m - low_m + 1)
        self.sweep_enabled_var.set(True)
        self.sweep_mode_var.set("range")
        if self.voice_id_var.get() == "hardware_capture_voice" and self.sweep_target_var.get() == "voice_params.start_freq_hz":
            self.sweep_target_var.set("voice_params.midi_note")
        self.sweep_start_var.set(str(low_m))
        self.sweep_step_var.set("1")
        self.sweep_count_var.set(str(count))
        self.item_count_var.set(str(count))
        self._append_log(f"Range-Sweep aus Tastatur gesetzt: start={low_m} ({midi_to_name(low_m)}), step=1, count={count}")

    def _collect_setup_bundle(self) -> dict:
        def get_var(name, default=""):
            v = getattr(self, name, None)
            return v.get() if v is not None and hasattr(v, "get") else default

        return {
            "schema": "synapssample.setup_bundle.v1",
            "voice_id": get_var("voice_id_var", "synapsdsp_voice"),
            "dsp_module": get_var("dsp_module_var", ""),
            "dsp_note": get_var("dsp_note_var", "36"),
            "dsp_velocity": get_var("dsp_velocity_var", "115"),
            "mod_id": get_var("mod_id_var", "synapsdsp_modifier"),
            "dsp_mod_name": get_var("dsp_mod_name_var", ""),
            "delay_time_ms": get_var("delay_time_ms_var", "240.0"),
            "feedback": get_var("feedback_var", "0.35"),
            "damping": get_var("damping_var", "0.5"),
            "mix": get_var("mix_var", "0.5"),
            "mod_dry_wet": get_var("mod_dry_wet_var", "0.75"),
            "job_json": get_var("job_json_var", "config/gui_job.json"),
            "post_config": get_var("post_config_var", "config/deep_rms_p02.json"),
            "export_config": get_var("export_config_var", "config/gui_export.json"),
            "chain_config": get_var("chain_config_var", "config/test_synapsdsp_chain.json"),
        }

    def save_setup_bundle(self) -> None:
        path = filedialog.asksaveasfilename(
            title="Komplett-Setup speichern",
            initialdir=str(Path(__file__).resolve().parent.parent / "config"),
            defaultextension=".json",
            filetypes=[("JSON Setup", "*.json"), ("Alle Dateien", "*.*")],
        )
        if not path:
            return
        if "_dsp" in locals():

            job["voice_id"] = _dsp["voice_id"]

            if _dsp.get("source_mode") == "dsp":

                vp = job.setdefault("voice_params", {})

                vp["module"] = _dsp.get("module", "")

                vp["preset"] = _dsp.get("preset") or ""

                vp["params"] = _dsp.get("params", {})

            job["modifiers"] = _dsp.get("modifiers", [])

            job["dsp_chain"] = _dsp.get("dsp_chain", [])

        Path(path).write_text(json.dumps(self._collect_setup_bundle(), indent=2) + "\n", encoding="utf-8")
        if hasattr(self, "_append_log"):
            self._append_log(f"Setup gespeichert: {path}")

    def load_setup_bundle(self) -> None:
        path = filedialog.askopenfilename(
            title="Komplett-Setup laden",
            initialdir=str(Path(__file__).resolve().parent.parent / "config"),
            filetypes=[("JSON Setup", "*.json"), ("Alle Dateien", "*.*")],
        )
        if not path:
            return
        data = json.loads(Path(path).read_text(encoding="utf-8"))
        mapping = {
            "voice_id": "voice_id_var",
            "dsp_module": "dsp_module_var",
            "dsp_note": "dsp_note_var",
            "dsp_velocity": "dsp_velocity_var",
            "mod_id": "mod_id_var",
            "dsp_mod_name": "dsp_mod_name_var",
            "delay_time_ms": "delay_time_ms_var",
            "feedback": "feedback_var",
            "damping": "damping_var",
            "mix": "mix_var",
            "mod_dry_wet": "mod_dry_wet_var",
            "job_json": "job_json_var",
            "post_config": "post_config_var",
            "export_config": "export_config_var",
            "chain_config": "chain_config_var",
        }
        for key, attr in mapping.items():
            if key in data and hasattr(self, attr):
                getattr(self, attr).set(str(data[key]))
        if hasattr(self, "_append_log"):
            self._append_log(f"Setup geladen: {path}")

    def _build_job_dict(self) -> dict:
        voice_id = self.voice_id_var.get().strip()
        voice_params: dict = {
            "duration_sec": float(self.duration_sec_var.get()),
            "start_freq_hz": float(self.start_freq_var.get()),
            "end_freq_hz": float(self.end_freq_var.get()),
            "gain": float(self.gain_var.get()),
        }
        if voice_id == "synapsdsp_voice":
            voice_params.update(
                {
                    "module": self.dsp_module_var.get().strip(),
                    "note": int(self.dsp_note_var.get()),
                    "velocity": int(self.dsp_velocity_var.get()),
                }
            )
        elif voice_id == "hardware_capture_voice":
            voice_params.update(
                {
                    "midi_port": self.midi_port_var.get().strip(),
                    "midi_channel": int(self.midi_channel_var.get()),
                    "midi_note": int(self.midi_note_var.get()),
                    "midi_velocity": int(self.midi_velocity_var.get()),
                    "note_gate_ms": int(self.note_gate_ms_var.get()),
                    "alsa_device": self.alsa_device_var.get().strip(),
                    "capture_sec": float(self.capture_sec_var.get()),
                    "dry_run_fallback": bool(self.dry_run_fallback_var.get()),
                }
            )

        modifiers = []
        mod_id = self.mod_id_var.get().strip()
        if mod_id and mod_id != "none":
            if mod_id == "synapsdsp_modifier":
                mod_params = {
                    "module": self.dsp_mod_name_var.get().strip(),
                    "delay_time_ms": float(self.delay_time_ms_var.get()),
                    "feedback": float(self.feedback_var.get()),
                    "damping": float(self.damping_var.get()),
                    "mix": float(self.mix_var.get()),
                    "dry_wet": float(self.mod_dry_wet_var.get()),
                }
            elif mod_id == "delay_modifier":
                mod_params = {
                    "delay_time_ms": float(self.delay_time_ms_var.get()),
                    "feedback": float(self.feedback_var.get()),
                    "dry_wet": float(self.mod_dry_wet_var.get()),
                }
            else:
                mod_params = {
                    "drive": float(self.mod_drive_var.get()),
                    "dry_wet": float(self.mod_dry_wet_var.get()),
                }
            modifiers.append(
                {
                    "id": mod_id,
                    "params": mod_params,
                }
            )

        job: dict = {
            "run_id": self.run_id_var.get().strip(),
            "output_root": self.output_root_var.get().strip(),
            "seed": int(self.seed_var.get()),
            "seed_mode": self.seed_mode_var.get().strip(),
            "item_count": int(self.item_count_var.get()),
            "abort_on_error": bool(self.abort_on_error_var.get()),
            "voice_id": voice_id,
            "voice_params": voice_params,
            "modifiers": modifiers,
            "key_range": self.key_range_var.get().strip(),
            "root_note": self.root_note_var.get().strip(),
            "audio": {
                "sample_rate": int(self.sample_rate_var.get()),
                "bit_depth": 24,
                "channels": int(self.channels_var.get()),
                "block_size": 256,
            },
        }

        if self.sweep_enabled_var.get():
            target = self.sweep_target_var.get().strip()
            if self.sweep_mode_var.get() == "values":
                raw_items = [x.strip() for x in self.sweep_values_var.get().split(",") if x.strip()]
                parsed_vals: list[int | float] = []
                for item in raw_items:
                    if "." in item:
                        parsed_vals.append(float(item))
                    else:
                        parsed_vals.append(int(item))
                job["sweep"] = {
                    "target": target,
                    "values": parsed_vals,
                }
            else:
                s_raw = self.sweep_start_var.get().strip()
                st_raw = self.sweep_step_var.get().strip()
                start_val: int | float = float(s_raw) if "." in s_raw else int(s_raw)
                step_val: int | float = float(st_raw) if "." in st_raw else int(st_raw)
                job["sweep"] = {
                    "target": target,
                    "start": start_val,
                    "step": step_val,
                    "count": int(self.sweep_count_var.get()),
                }

        _dsp = self._export_dsp_payload()
        job["voice_id"] = _dsp["voice_id"]
        if _dsp.get("source_mode") == "dsp":
            vp = job.setdefault("voice_params", {})
            vp["module"] = _dsp.get("module", "")
            vp["preset"] = _dsp.get("preset", "")
            vp["params"] = _dsp.get("params", {})
        job["modifiers"] = _dsp.get("modifiers", [])
        job["dsp_chain"] = _dsp.get("dsp_chain", [])
        return job

    def _build_export_dict(self) -> dict:
        targets: list[str] = []
        if self.target_mpc_var.get():
            targets.append("mpc_x")
        if self.target_ableton_var.get():
            targets.append("ableton_live")
        if not targets:
            targets.append("ableton_live")

        return {
            "pack_id": self.pack_id_var.get().strip(),
            "output_root": self.export_root_var.get().strip(),
            "targets": targets,
            "key_range": self.key_range_var.get().strip(),
            "root_note": self.root_note_var.get().strip(),
            "mpc_max_name_len": int(self.mpc_max_len_var.get()),
            "include_warn": True,
        }

    def load_job_config(self, path_str: str | None = None) -> None:
        chosen: Path | None = None
        if path_str:
            cand = Path(path_str)
            chosen = cand if cand.is_absolute() else (self.project_dir / cand)
        else:
            file_path = filedialog.askopenfilename(
                title="Job-JSON laden",
                initialdir=str(self.config_dir),
                filetypes=[("JSON files", "*.json"), ("All files", "*.*")],
            )
            if file_path:
                chosen = Path(file_path)

        if not chosen or not chosen.exists():
            return

        try:
            data = json.loads(chosen.read_text(encoding="utf-8"))
        except Exception as exc:
            messagebox.showerror("Job laden", f"Ungueltige JSON-Datei:\n{exc}")
            self._append_log(f"FEHLER beim Laden von {chosen}: {exc}")
            return

        try:
            rel_str = str(chosen.relative_to(self.project_dir))
        except ValueError:
            rel_str = str(chosen)
        self.job_file_var.set(rel_str)

        if "run_id" in data:
            self.run_id_var.set(str(data["run_id"]))
            self.pack_id_var.set(f"{data['run_id']}_p01")
        if "output_root" in data:
            self.output_root_var.set(str(data["output_root"]))
        if "seed" in data:
            self.seed_var.set(str(data["seed"]))
        if "seed_mode" in data:
            self.seed_mode_var.set(str(data["seed_mode"]))
        if "item_count" in data:
            self.item_count_var.set(str(data["item_count"]))
        if "abort_on_error" in data:
            self.abort_on_error_var.set(bool(data["abort_on_error"]))
        if "key_range" in data and data["key_range"] is not None:
            self.key_range_var.set(str(data["key_range"]))
        if "root_note" in data and data["root_note"] is not None:
            self.root_note_var.set(str(data["root_note"]))

        audio_cfg = data.get("audio") or {}
        if "sample_rate" in audio_cfg:
            self.sample_rate_var.set(str(audio_cfg["sample_rate"]))
        if "channels" in audio_cfg:
            self.channels_var.set(str(audio_cfg["channels"]))

        if "voice_id" in data:
            self.voice_id_var.set(str(data["voice_id"]))
        vp = data.get("voice_params") or {}
        if "duration_sec" in vp:
            self.duration_sec_var.set(str(vp["duration_sec"]))
        if "start_freq_hz" in vp:
            self.start_freq_var.set(str(vp["start_freq_hz"]))
        if "end_freq_hz" in vp:
            self.end_freq_var.set(str(vp["end_freq_hz"]))
        if "gain" in vp:
            self.gain_var.set(str(vp["gain"]))
        if "midi_port" in vp:
            self.midi_port_var.set(str(vp["midi_port"]))
        if "midi_channel" in vp:
            self.midi_channel_var.set(str(vp["midi_channel"]))
        if "midi_note" in vp:
            self.midi_note_var.set(str(vp["midi_note"]))
        if "midi_velocity" in vp:
            self.midi_velocity_var.set(str(vp["midi_velocity"]))
        if "note_gate_ms" in vp:
            self.note_gate_ms_var.set(str(vp["note_gate_ms"]))
        if "alsa_device" in vp:
            self.alsa_device_var.set(str(vp["alsa_device"]))
        if "capture_sec" in vp:
            self.capture_sec_var.set(str(vp["capture_sec"]))
        if "dry_run_fallback" in vp:
            self.dry_run_fallback_var.set(bool(vp["dry_run_fallback"]))
        if "module" in vp:
            self.dsp_module_var.set(str(vp["module"]))
        if "note" in vp:
            self.dsp_note_var.set(str(vp["note"]))
        if "velocity" in vp:
            self.dsp_velocity_var.set(str(vp["velocity"]))

        mods = data.get("modifiers") or []
        if mods and isinstance(mods, list):
            first_mod = mods[0]
            m_id = str(first_mod.get("id", "none"))
            self.mod_id_var.set(m_id)
            mp = first_mod.get("params") or {}
            if "drive" in mp:
                self.mod_drive_var.set(str(mp["drive"]))
            if "delay_time_ms" in mp:
                self.delay_time_ms_var.set(str(mp["delay_time_ms"]))
            if "module" in mp:
                self.dsp_mod_name_var.set(str(mp["module"]))
            if "damping" in mp:
                self.damping_var.set(str(mp["damping"]))
            if "mix" in mp:
                self.mix_var.set(str(mp["mix"]))
            if "feedback" in mp:
                self.feedback_var.set(str(mp["feedback"]))
            if "dry_wet" in mp:
                self.mod_dry_wet_var.set(str(mp["dry_wet"]))
        else:
            self.mod_id_var.set("none")

        sweep = data.get("sweep")
        if isinstance(sweep, dict):
            self.sweep_enabled_var.set(True)
            if "target" in sweep:
                self.sweep_target_var.set(str(sweep["target"]))
            if isinstance(sweep.get("values"), list):
                self.sweep_mode_var.set("values")
                self.sweep_values_var.set(", ".join(str(v) for v in sweep["values"]))
                self.selected_notes = [int(v) for v in sweep["values"] if isinstance(v, (int, float)) and 24 <= int(v) <= 72]
                self._refresh_keyboard_highlights()
            elif "start" in sweep:
                self.sweep_mode_var.set("range")
                self.sweep_start_var.set(str(sweep["start"]))
                self.sweep_step_var.set(str(sweep.get("step", 1)))
                self.sweep_count_var.set(str(sweep.get("count", 1)))
        else:
            self.sweep_enabled_var.set(False)

        self._append_log(f"Job geladen: {rel_str}")

    def save_configs(self) -> bool:
        try:
            job_obj = self._build_job_dict()
            exp_obj = self._build_export_dict()

            job_path = self.project_dir / self.job_file_var.get().strip()
            exp_path = self.project_dir / self.export_cfg_var.get().strip()
            job_path.parent.mkdir(parents=True, exist_ok=True)
            exp_path.parent.mkdir(parents=True, exist_ok=True)

            job_path.write_text(json.dumps(job_obj, indent=2) + "\n", encoding="utf-8")
            exp_path.write_text(json.dumps(exp_obj, indent=2) + "\n", encoding="utf-8")
            self._append_log(f"Gespeichert: {job_path.relative_to(self.project_dir)} & {exp_path.relative_to(self.project_dir)}")
            return True
        except Exception as exc:
            messagebox.showerror("Konfiguration", f"Fehler beim Speichern:\n{exc}")
            self._append_log(f"FEHLER beim Speichern: {exc}")
            return False

    def _next_run_and_pack_ids(self) -> tuple[str, str]:
        raw_root = Path(self.output_root_var.get().strip())
        if not raw_root.is_absolute():
            raw_root = self.project_dir / raw_root

        base_run = self.run_id_var.get().strip() or f"{dt.date.today().isoformat()}_gui-session_r01"
        m = re.match(r"^(.*?)_r(\d+)$", base_run)
        if m:
            prefix = m.group(1)
            n = int(m.group(2)) + 1
        else:
            prefix = base_run
            n = 1

        while True:
            cand_run = f"{prefix}_r{n:02d}"
            if not (raw_root / cand_run).exists():
                break
            n += 1

        cand_pack = f"{cand_run}_p01"
        return cand_run, cand_pack

    def bump_run_id(self) -> None:
        new_run, new_pack = self._next_run_and_pack_ids()
        self.run_id_var.set(new_run)
        self.pack_id_var.set(new_pack)
        self._append_log(f"Neue Run-ID gesetzt: {new_run} (Pack: {new_pack})")

    def _ensure_fresh_run_id_if_needed(self) -> None:
        raw_root = Path(self.output_root_var.get().strip())
        if not raw_root.is_absolute():
            raw_root = self.project_dir / raw_root
        run_dir = raw_root / self.run_id_var.get().strip()
        if (run_dir / "state.json").exists():
            new_run, new_pack = self._next_run_and_pack_ids()
            self._append_log(f"state.json existiert bereits in {run_dir.name} -> wechsle auf {new_run}")
            self.run_id_var.set(new_run)
            self.pack_id_var.set(new_pack)

    def _cli_cmd_for_stage(self, stage: str) -> list[str]:
        cli = self.cli_path_var.get().strip()
        run_id = self.run_id_var.get().strip()
        pack_id = self.pack_id_var.get().strip()
        raw_dir = Path(self.output_root_var.get().strip()) / run_id
        proc_dir = Path(self.proc_root_var.get().strip()) / pack_id

        if stage == "run":
            return [cli, "run", self.job_file_var.get().strip()]
        if stage == "resume":
            return [cli, "resume", str(raw_dir)]
        if stage == "post":
            return [cli, "post", str(raw_dir), self.proc_cfg_var.get().strip()]
        if stage == "export":
            return [cli, "export", str(proc_dir), self.export_cfg_var.get().strip()]
        raise ValueError(f"Unbekannter Stage: {stage}")

    def run_cli_stage(self, stage: str) -> None:
        if stage == "run":
            self._ensure_fresh_run_id_if_needed()
        if not self.save_configs():
            return
        cmd = self._cli_cmd_for_stage(stage)
        threading.Thread(target=self._exec_commands, args=([cmd],), daemon=True).start()

    def run_full_pipeline(self) -> None:
        self._ensure_fresh_run_id_if_needed()
        if not self.save_configs():
            return
        cmds = [
            self._cli_cmd_for_stage("run"),
            self._cli_cmd_for_stage("post"),
            self._cli_cmd_for_stage("export"),
        ]
        threading.Thread(target=self._exec_commands, args=(cmds,), daemon=True).start()

    def _exec_commands(self, cmds: list[list[str]]) -> None:
        for cmd in cmds:
            self._append_log("$ " + " ".join(cmd))
            try:
                proc = subprocess.Popen(
                    cmd,
                    cwd=str(self.project_dir),
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    text=True,
                )
                assert proc.stdout is not None
                for line in proc.stdout:
                    self._append_log(line.rstrip())
                rc = proc.wait()
                if rc != 0:
                    self._append_log(f"FEHLER: Exit-Code {rc}")
                    return
            except Exception as exc:
                self._append_log(f"FEHLER beim Ausfuehren: {exc}")
                return
        self._append_log("FERTIG.")

    def _on_voice_selected(self, _event=None) -> None:
        voice = self.voice_id_var.get().strip()
        if voice in {"bass_synth_voice", "pad_synth_voice", "piano_synth_voice", "fm_bell_voice", "pluck_synth_voice", "supersaw_synth_voice", "sub_drone_voice"}:
            if self.sweep_target_var.get().strip() != "voice_params.midi_note":
                self.sweep_target_var.set("voice_params.midi_note")
                self._append_log(f"Sweep-Target fuer {voice} automatisch auf voice_params.midi_note gesetzt.")

    def _append_log(self, msg: str) -> None:
        ts = dt.datetime.now().strftime("%H:%M:%S")
        self.after(0, self._write_log_line, f"[{ts}] {msg}\n")

    def _write_log_line(self, line: str) -> None:
        self.log_widget.insert("end", line)
        self.log_widget.see("end")

    def _clear_log(self) -> None:
        self.log_widget.delete("1.0", "end")


    # === SYNAPS_DSP_GUI_METHODS_START ===
    def _set_widget_state_recursive(self, widget, state: str) -> None:
        for child in widget.winfo_children():
            try:
                child.configure(state=state)
            except Exception:
                pass
            self._set_widget_state_recursive(child, state)

    def _on_source_mode_changed(self, *_args) -> None:
        mode = (self.source_mode_var.get() or "dsp").strip().lower()
        is_hw = mode == "hardware"
        if hasattr(self, "voice_id_var"):
            self.voice_id_var.set("hardware_capture_voice" if is_hw else "synapsdsp_voice")
        if not is_hw and getattr(self, "dsp_sources", None):
            if self.dsp_module_var.get() not in self.dsp_sources:
                self.dsp_module_var.set("deep_kick" if "deep_kick" in self.dsp_sources else self.dsp_sources[0])
        if hasattr(self, "dsp_source_frame"):
            self._set_widget_state_recursive(self.dsp_source_frame, "disabled" if is_hw else "normal")
        if hasattr(self, "hw_capture_frame"):
            self._set_widget_state_recursive(self.hw_capture_frame, "normal" if is_hw else "disabled")

    def _refresh_dsp_presets_and_params(self, *_args) -> None:
        mod = self.dsp_module_var.get().strip()
        entry = self.dsp_catalog.get(mod, {})
        presets = list(entry.get("presets", {}).keys())
        if hasattr(self, "dsp_preset_combo"):
            self.dsp_preset_combo["values"] = presets
            if presets and self.dsp_preset_var.get() not in presets:
                self.dsp_preset_var.set(presets[0])
            elif not presets:
                self.dsp_preset_var.set("")
        self._rebuild_dsp_param_grid(entry.get("params", []))

    def _rebuild_dsp_param_grid(self, params: list[dict]) -> None:
        if not hasattr(self, "dsp_params_frame"):
            return
        for child in self.dsp_params_frame.winfo_children():
            child.destroy()
        self.dsp_param_vars.clear()
        for idx, pspec in enumerate(params[:16]):
            pname = str(pspec.get("name", f"p{idx}"))
            var = tk.StringVar(value=str(pspec.get("default", 0.0)))
            self.dsp_param_vars[pname] = var
            r, c = divmod(idx, 2)
            ttk.Label(self.dsp_params_frame, text=pname, width=14).grid(row=r, column=c * 2, sticky="w", padx=(0, 2), pady=1)
            ttk.Entry(self.dsp_params_frame, textvariable=var, width=8).grid(row=r, column=c * 2 + 1, sticky="w", padx=(0, 6), pady=1)

    def _apply_selected_dsp_preset(self, *_args) -> None:
        mod = self.dsp_module_var.get().strip()
        pname = self.dsp_preset_var.get().strip()
        preset = self.dsp_catalog.get(mod, {}).get("presets", {}).get(pname, {})
        pvals = preset.get("params", preset) if isinstance(preset, dict) else {}
        if isinstance(pvals, dict):
            for k, v in pvals.items():
                if k in self.dsp_param_vars:
                    self.dsp_param_vars[k].set(str(v))

    def _chain_add(self) -> None:
        eff = self.dsp_chain_effect_var.get().strip()
        if not eff:
            return
        presets = list(self.dsp_catalog.get(eff, {}).get("presets", {}).keys())
        self.dsp_chain.append({"module": eff, "preset": presets[0] if presets else "", "params": {}})
        self._chain_refresh()

    def _chain_remove(self) -> None:
        if not hasattr(self, "dsp_chain_listbox"):
            return
        sel = self.dsp_chain_listbox.curselection()
        if sel:
            self.dsp_chain.pop(sel[0])
            self._chain_refresh()

    def _chain_move(self, delta: int) -> None:
        if not hasattr(self, "dsp_chain_listbox"):
            return
        sel = self.dsp_chain_listbox.curselection()
        if not sel:
            return
        i = sel[0]
        j = i + delta
        if 0 <= j < len(self.dsp_chain):
            self.dsp_chain[i], self.dsp_chain[j] = self.dsp_chain[j], self.dsp_chain[i]
            self._chain_refresh()
            self.dsp_chain_listbox.selection_set(j)

    def _chain_refresh(self) -> None:
        if not hasattr(self, "dsp_chain_listbox"):
            return
        self.dsp_chain_listbox.delete(0, "end")
        for idx, item in enumerate(self.dsp_chain):
            pr = f" [{item['preset']}]" if item.get("preset") else ""
            self.dsp_chain_listbox.insert("end", f"{idx+1}. {item['module']}{pr}")

    def _build_modifiers_from_chain(self) -> list[dict]:
        mods: list[dict] = []
        for item in self.dsp_chain:
            mod_name = str(item.get("module", "")).strip()
            if not mod_name or mod_name == "none":
                continue
            params = dict(item.get("params") or {})
            preset = str(item.get("preset", "")).strip()
            if preset:
                params.setdefault("preset", preset)
            params["module"] = mod_name
            mods.append({
                "id": "synapsdsp_modifier",
                "params": params,
            })
        return mods

    def _export_dsp_payload(self) -> dict:
        mode = (self.source_mode_var.get() or "dsp").strip().lower()
        mod = self.dsp_module_var.get().strip()
        modifiers = self._build_modifiers_from_chain()
        if mode == "hardware":
            return {
                "source_mode": "hardware",
                "voice_id": "hardware_capture_voice",
                "hardware": {
                    "alsa_device": self.alsa_device_var.get().strip() if hasattr(self, "alsa_device_var") else "",
                    "midi_port": self.midi_port_var.get().strip() if hasattr(self, "midi_port_var") else "",
                    "midi_note": self.midi_note_var.get().strip() if hasattr(self, "midi_note_var") else "60",
                    "gate_ms": self.note_gate_ms_var.get().strip() if hasattr(self, "note_gate_ms_var") else "120",
                    "dry_run_fallback": bool(self.dry_run_fallback_var.get()) if hasattr(self, "dry_run_fallback_var") else False,
                },
                "modifiers": modifiers,
                "dsp_chain": list(self.dsp_chain),
            }
        return {
            "source_mode": "dsp",
            "voice_id": "synapsdsp_voice",
            "module": mod,
            "preset": self.dsp_preset_var.get().strip(),
            "params": {k: float(v.get()) for k, v in self.dsp_param_vars.items() if self._is_float(v.get())},
            "modifiers": modifiers,
            "dsp_chain": list(self.dsp_chain),
        }
    @staticmethod
    def _is_float(val: str) -> bool:
        try:
            float(val)
            return True
        except Exception:
            return False
    @staticmethod
    def _norm_param_key(name: str) -> str:
        s = re.sub(r"[^a-z0-9]+", "_", str(name).strip().lower()).strip("_")
        return s

    def _chain_on_select(self, *_args) -> None:
        if not hasattr(self, "dsp_chain_listbox"):
            return
        sel = self.dsp_chain_listbox.curselection()
        if not sel:
            self._dsp_chain_selected_idx = None
            return
        idx = sel[0]
        if idx >= len(self.dsp_chain):
            return
        self._dsp_chain_selected_idx = idx
        item = self.dsp_chain[idx]
        eff = str(item.get("module", "")).strip()
        entry = self.dsp_catalog.get(eff, {})
        presets = list(entry.get("presets", {}).keys())
        if hasattr(self, "dsp_chain_slot_preset_combo"):
            self.dsp_chain_slot_preset_combo["values"] = presets
        cur_preset = str(item.get("preset", "") or "")
        self.dsp_chain_slot_preset_var.set(cur_preset if cur_preset in presets else (presets[0] if presets else ""))

        specs = entry.get("params", [])
        cur_params = item.get("params") if isinstance(item.get("params"), dict) else {}
        if not hasattr(self, "dsp_chain_params_frame"):
            return
        for child in self.dsp_chain_params_frame.winfo_children():
            child.destroy()
        self.dsp_chain_param_vars.clear()

        seen_norm: set[str] = set()
        ordered: list[tuple[str, str, object]] = []
        spec_map: dict[str, dict] = {}

        for s in specs:
            if not isinstance(s, dict) or not s.get("name"):
                continue
            raw_name = str(s["name"])
            norm = self._norm_param_key(raw_name)
            spec_map[norm] = s
            if norm and norm not in seen_norm:
                seen_norm.add(norm)
                ordered.append((norm, raw_name, s.get("default", 0.0)))

        for k, v in cur_params.items():
            raw_name = str(k)
            norm = self._norm_param_key(raw_name)
            if not norm:
                continue
            if norm not in seen_norm:
                seen_norm.add(norm)
                ordered.append((norm, raw_name, v))

        for i, (norm_key, label_name, default_val) in enumerate(ordered[:16]):
            val = cur_params.get(norm_key, cur_params.get(label_name, default_val))
            var = tk.StringVar(value=str(val))
            var.trace_add("write", lambda *_a, k=norm_key, v=var: self._chain_param_write(k, v))
            self.dsp_chain_param_vars[norm_key] = var
            r, c = divmod(i, 2)
            ttk.Label(self.dsp_chain_params_frame, text=label_name, width=12).grid(row=r, column=c * 2, sticky="w", padx=(0, 2), pady=1)
            ttk.Entry(self.dsp_chain_params_frame, textvariable=var, width=8).grid(row=r, column=c * 2 + 1, sticky="w", padx=(0, 6), pady=1)
    def _chain_param_write(self, key: str, var: tk.StringVar) -> None:
        idx = self._dsp_chain_selected_idx
        if idx is None or idx >= len(self.dsp_chain):
            return
        item = self.dsp_chain[idx]
        params = item.setdefault("params", {})
        raw = var.get().strip()
        if self._is_float(raw):
            params[key] = float(raw)

    def _chain_apply_slot_preset(self, *_args) -> None:
        idx = self._dsp_chain_selected_idx
        if idx is None or idx >= len(self.dsp_chain):
            return
        item = self.dsp_chain[idx]
        eff = str(item.get("module", "")).strip()
        pname = self.dsp_chain_slot_preset_var.get().strip()
        item["preset"] = pname
        preset = self.dsp_catalog.get(eff, {}).get("presets", {}).get(pname, {})
        pvals = preset.get("params", preset) if isinstance(preset, dict) else {}
        if isinstance(pvals, dict):
            item["params"] = {str(k): float(v) for k, v in pvals.items() if self._is_float(str(v))}
        self._chain_refresh()
        self.dsp_chain_listbox.selection_set(idx)
        self._chain_on_select()

    # === SYNAPS_DSP_GUI_METHODS_END ===

def main() -> None:
    project_dir = Path(__file__).resolve().parent.parent
    app = SynapsSampleGUI(project_dir)
    app.mainloop()


def _synaps_find_audio_player():
    for cmd in ("pw-play", "paplay", "aplay", "ffplay"):
        if shutil.which(cmd):
            return cmd
    return None


def _synaps_get_var_value(gui_obj, candidates, default_val):
    if gui_obj is None:
        return default_val
    sources = [gui_obj]
    parent = getattr(gui_obj, "master", None)
    if parent is not None:
        sources.append(parent)
    if hasattr(gui_obj, "_root"):
        try:
            r = gui_obj._root()
            if r is not None:
                sources.append(r)
        except Exception:
            pass
    for src_obj in sources:
        for name in candidates:
            var = getattr(src_obj, name, None)
            if var is not None and hasattr(var, "get"):
                try:
                    raw = str(var.get()).strip()
                    if raw != "":
                        return raw
                except Exception:
                    pass
    return default_val

def _synaps_play_preview(midi_note: int, gui_obj=None) -> None:
    player = _synaps_find_audio_player()
    if not player:
        if gui_obj is not None and hasattr(gui_obj, "_append_log"):
            gui_obj._append_log("Vorschau-Hinweis: Kein Audio-Player (pw-play/paplay/aplay/ffplay) im PATH gefunden.")
        return

    try:
        sr = max(8000, int(float(_synaps_get_var_value(gui_obj, ["sample_rate_var", "sr_var"], "48000"))))
    except Exception:
        sr = 48000
    try:
        ch = max(1, min(2, int(float(_synaps_get_var_value(gui_obj, ["channels_var", "ch_var"], "2")))))
    except Exception:
        ch = 2

    voice = _synaps_get_var_value(gui_obj, ["voice_id_var", "voice_var"], "").strip()

    try:
        dur_sec = max(0.05, min(15.0, float(_synaps_get_var_value(gui_obj, ["duration_sec_var", "duration_var", "dur_var"], "0.5"))))
    except Exception:
        dur_sec = 0.5

    try:
        gain = max(0.0, min(1.5, float(_synaps_get_var_value(gui_obj, ["gain_var", "voice_gain_var"], "0.72"))))
    except Exception:
        gain = 0.72

    try:
        start_hz = float(_synaps_get_var_value(gui_obj, ["start_freq_var", "start_freq_hz_var"], "0"))
    except Exception:
        start_hz = 0.0
    try:
        end_hz = float(_synaps_get_var_value(gui_obj, ["end_freq_var", "end_freq_hz_var"], "0"))
    except Exception:
        end_hz = 0.0

    note_hz = 440.0 * (2.0 ** ((int(midi_note) - 69) / 12.0))
    if "kick" in voice and start_hz > 0.0:
        f_start = start_hz
        f_end = end_hz if end_hz > 0.0 else max(20.0, f_start * 0.4)
    else:
        f_start = note_hz
        f_end = end_hz if end_hz > 0.0 else note_hz

    n_frames = max(1, int(sr * dur_sec))
    atk_frames = max(1, int(sr * 0.008))
    rel_frames = max(1, min(n_frames // 2, int(sr * 0.08)))

    tmp_wav = Path(tempfile.gettempdir()) / f"synaps_preview_{int(midi_note)}.wav"
    frames = bytearray()
    phase1 = 0.0
    phase2 = 0.0

    for i in range(n_frames):
        pos = i / max(1, n_frames - 1)
        freq = f_start + (f_end - f_start) * pos

        env = 1.0
        if i < atk_frames:
            env *= i / atk_frames
        rem = n_frames - i
        if rem < rel_frames:
            env *= rem / rel_frames

        if "kick" in voice:
            sig = math.sin(2.0 * math.pi * phase1)
        elif "bass" in voice or "sub" in voice:
            sig = 0.65 * math.sin(2.0 * math.pi * phase1) + 0.35 * (2.0 * phase2 - 1.0)
        elif "pad" in voice or "supersaw" in voice:
            sig = 0.55 * math.sin(2.0 * math.pi * phase1) + 0.45 * math.sin(2.0 * math.pi * phase2)
        elif "fm" in voice:
            mod = 2.5 * math.sin(2.0 * math.pi * phase2)
            sig = math.sin(2.0 * math.pi * phase1 + mod)
        else:
            sig = 0.75 * math.sin(2.0 * math.pi * phase1) + 0.25 * math.sin(4.0 * math.pi * phase1)

        sample_val = max(-0.98, min(0.98, sig * env * gain * 0.65))
        pcm = int(sample_val * 32767.0)
        packed = struct.pack("<h", pcm)
        for _ in range(ch):
            frames.extend(packed)

        phase1 = (phase1 + freq / sr) % 1.0
        r2 = 0.5 if ("bass" in voice or "sub" in voice) else (1.4983070768766815 if "pad" in voice else 2.414)
        phase2 = (phase2 + ((freq * r2) / sr)) % 1.0

    with wave.open(str(tmp_wav), "wb") as wf:
        wf.setnchannels(ch)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(bytes(frames))

    args = ["ffplay", "-nodisp", "-autoexit", "-loglevel", "quiet", str(tmp_wav)] if player == "ffplay" else [player, str(tmp_wav)]
    try:
        subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    except Exception as exc:
        if gui_obj is not None and hasattr(gui_obj, "_append_log"):
            gui_obj._append_log(f"Vorschau-Fehler ({player}): {exc}")



if __name__ == "__main__":
    main()

# === SYNAPS_DSP_GUI_CONTROLS_START ===
import tkinter as tk
from tkinter import ttk

SYNAPS_DSP_PARAM_SPECS = {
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
}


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

    entries = {}

    def get_current_target_params(mod_id: str):
        if not isinstance(job, dict):
            return None
        if mod_id == "synaps_drum_voice":
            return job.setdefault("voice_params", {})
        mods = job.setdefault("modifiers", [])
        idx = max(0, int(mod_index_var.get()))
        while len(mods) <= idx:
            mods.append({"id": mod_id, "params": {}})
        if not isinstance(mods[idx], dict):
            mods[idx] = {"id": mod_id, "params": {}}
        mods[idx]["id"] = mod_id
        return mods[idx].setdefault("params", {})

    def rebuild_form(*_args):
        for child in form_frame.winfo_children():
            child.destroy()
        entries.clear()

        mod_id = module_var.get()
        specs = SYNAPS_DSP_PARAM_SPECS.get(mod_id, [])
        existing = get_current_target_params(mod_id) or {}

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

            ttk.Label(form_frame, text=f"[{min_val} .. {max_val}]").grid(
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
# === SYNAPS_DSP_GUI_CONTROLS_END ===
