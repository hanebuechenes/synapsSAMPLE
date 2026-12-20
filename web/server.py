from __future__ import annotations

import json
import os
import sqlite3
import subprocess
import threading
import uuid
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

from fastapi import FastAPI, HTTPException
from fastapi.responses import FileResponse, HTMLResponse
from pydantic import BaseModel, Field

APP_ROOT = Path(os.environ.get("SYNAPS_SAMPLE_WORK_DIR", "/opt/synapsSAMPLE"))
CPP_CLI = Path(os.environ.get("SYNAPS_SAMPLE_CPP_CLI", str(APP_ROOT / "build" / "synapssample_cli")))
CLI_BIN = Path(os.environ.get("SYNAPS_SAMPLE_CLI", "/usr/local/bin/synapsSAMPLE"))
RAW_DIR = Path(os.environ.get("SYNAPS_SAMPLE_RAW_DIR", str(APP_ROOT / "01_raw")))
PROC_DIR = Path(os.environ.get("SYNAPS_SAMPLE_PROC_DIR", str(APP_ROOT / "02_processed")))
OUT_DIR = Path(os.environ.get("SYNAPS_SAMPLE_OUT_DIR", str(APP_ROOT / "04_exports")))
STAGING_DIR = Path(os.environ.get("SYNAPS_SAMPLE_STAGING_DIR", str(APP_ROOT / "staging")))
CONFIG_DIR = APP_ROOT / "config"
DB_PATH = Path(os.environ.get("SYNAPS_SAMPLE_JOBS_DB", str(APP_ROOT / "data" / "web_jobs.sqlite")))
DEDUP_SCRIPT = APP_ROOT / "tools" / "check_dedup_pg.py"
SYNC_SCRIPT = APP_ROOT / "tools" / "sync_release_pg.py"

DSP_CANDIDATE_DIRS = [
    Path(os.environ.get("SYNAPS_DSP_MODULES_DIR", "/opt/synapsDSP/modules")),
    Path("/opt/synapsSAMPLE/presets"),
    Path("/opt/synaps-sample/profiles"),
    APP_ROOT / "config",
]

for d in (RAW_DIR, PROC_DIR, OUT_DIR, STAGING_DIR, CONFIG_DIR, DB_PATH.parent):
    d.mkdir(parents=True, exist_ok=True)

app = FastAPI(title="SynapsLabs synapsSAMPLE Web Console", version="3.1.0")
_LOCK = threading.Lock()


class PipelineRequest(BaseModel):
    action: str = Field(default="pipeline")
    run_id: str = Field(default="2026-12-20_gui-session_r01")
    pack_id: str = Field(default="2026-12-20_gui-session_r01_p01")
    job_config: str = Field(default="gui_job.json")
    proc_config: str = Field(default="example_proc.json")
    export_config: str = Field(default="gui_export.json")
    raw_dir: str | None = None
    proc_dir: str | None = None
    run_target: str | None = None
    abort_on_error: bool = False
    dedup_mode: str = Field(default="block", pattern="^(block|warn|off)$")
    ignore_pack: str | None = None


class ConfigSaveRequest(BaseModel):
    name: str
    content: str


class SyncReleaseRequest(BaseModel):
    pack_id: str


def _now_iso() -> str:
    return datetime.now(timezone.utc).isoformat()


def _db() -> sqlite3.Connection:
    conn = sqlite3.connect(str(DB_PATH), check_same_thread=False)
    conn.row_factory = sqlite3.Row
    return conn


def _init_db() -> None:
    with _db() as conn:
        conn.execute(
            """
            CREATE TABLE IF NOT EXISTS jobs (
                id TEXT PRIMARY KEY,
                created_at TEXT NOT NULL,
                status TEXT NOT NULL,
                action TEXT NOT NULL DEFAULT 'pipeline',
                run_id TEXT NOT NULL DEFAULT '',
                pack_id TEXT NOT NULL DEFAULT '',
                command TEXT NOT NULL,
                log_path TEXT NOT NULL,
                exit_code INTEGER
            )
            """
        )
        cols = {r[1] for r in conn.execute("PRAGMA table_info(jobs)").fetchall()}
        if "action" not in cols:
            conn.execute("ALTER TABLE jobs ADD COLUMN action TEXT NOT NULL DEFAULT 'pipeline'")
        if "run_id" not in cols:
            conn.execute("ALTER TABLE jobs ADD COLUMN run_id TEXT NOT NULL DEFAULT ''")
        if "pack_id" not in cols:
            conn.execute("ALTER TABLE jobs ADD COLUMN pack_id TEXT NOT NULL DEFAULT ''")
        conn.commit()


_init_db()


def _discover_dsp_catalog() -> dict[str, dict[str, Any]]:
    sources: dict[str, dict[str, Any]] = {
        "dub_chord": {"presets": ["05_regennasser_pflaster_dub", "01_deep_chord", "02_tape_wash"], "params": {}},
        "spacedrone": {"presets": ["default"], "params": {}},
        "subterranea": {"presets": ["default"], "params": {}},
        "mycelium": {"presets": ["default"], "params": {}},
    }
    effects: dict[str, dict[str, Any]] = {
        "chain_filter": {"presets": ["01_svf_lp", "02_svf_hp", "03_svf_bp"], "params": {}},
    }
    ignore_names = {"presets", "profiles", "config", "manifest", "index", "catalog"}

    def norm_name(raw: str) -> str:
        name = raw.strip()
        if name.endswith(".synapsdsp"):
            name = name[:-len(".synapsdsp")]
        return name.strip()

    noise_prefixes = (
        "test_", "example_", "gui_", "sweep_", "deep_pack_", "deep_rms_", "synaps_drum_",
    )
    noise_suffixes = (
        "_job", "_export", "_proc", "_chain",
    )
    noise_exact = {
        "synapsdsp_chain", "deep_rms_p02", "presets", "profiles", "config",
    }
    for base in DSP_CANDIDATE_DIRS:
        if not base.exists() or base.resolve() == CONFIG_DIR.resolve():
            continue
        for p in sorted(base.rglob("*.json")):
            if p.name.startswith("."):
                continue
            try:
                data = json.loads(p.read_text(encoding="utf-8"))
            except Exception:
                continue
            if not isinstance(data, dict):
                continue

            raw_mod = data.get("module")
            if not raw_mod:
                parts = [part for part in p.relative_to(base).parts[:-1] if part.lower() != "presets"]
                raw_mod = parts[-1] if parts else p.stem
            mod = norm_name(str(raw_mod))
            mod_l = mod.lower()
            if (
                not mod
                or mod_l in ignore_names
                or mod_l in noise_exact
                or mod_l.startswith(noise_prefixes)
                or mod_l.endswith(noise_suffixes)
            ):
                continue

            is_effect = mod.startswith("chain_") or str(data.get("category", "")).lower() in {"effect", "effects", "fx", "modifier"}
            target = effects if is_effect else sources
            entry = target.setdefault(mod, {"presets": [], "params": {}})

            preset_raw = data.get("preset") or data.get("name") or (p.stem if "presets" in p.parts else "default")
            preset_name = norm_name(str(preset_raw))
            if preset_name and preset_name.lower() not in ignore_names and preset_name not in entry["presets"]:
                entry["presets"].append(preset_name)

            if isinstance(data.get("params"), dict):
                entry["params"].update(data["params"])

    for fx_name in ("cloud_reverb", "sub_pump_duck", "tape_dub_echo"):
        sources.pop(fx_name, None)
    return {"sources": sources, "effects": effects, "modules": sources}


def _resolve_cfg(name: str) -> Path:
    p = Path(name)
    if p.is_absolute() and p.exists():
        return p
    cand = CONFIG_DIR / p.name
    if cand.exists():
        return cand
    return APP_ROOT / name


def _build_commands(req: PipelineRequest) -> list[list[str]]:
    cli = str(CPP_CLI if CPP_CLI.exists() else CLI_BIN)
    job_cfg = str(_resolve_cfg(req.job_config))
    proc_cfg = str(_resolve_cfg(req.proc_config))
    exp_cfg = str(_resolve_cfg(req.export_config))
    raw_run = req.raw_dir or str(RAW_DIR / req.run_id)
    proc_run = req.proc_dir or str(PROC_DIR / req.pack_id)

    if req.action == "build":
        return [["cmake", "--build", str(APP_ROOT / "build"), "-j"]]
    if req.action == "schema":
        return [[cli, "schema"]]
    if req.action == "summary":
        return [[cli, "summary", req.run_target or proc_run]]
    if req.action == "run":
        return [[cli, "run", job_cfg]]
    if req.action == "resume":
        return [[cli, "resume", req.run_target or raw_run]]
    if req.action == "post":
        return [[cli, "post", raw_run, proc_cfg]]
    if req.action == "export":
        cmds = [[cli, "export", proc_run, exp_cfg]]
        if req.dedup_mode != "off" and DEDUP_SCRIPT.exists():
            dcmd = ["python3", str(DEDUP_SCRIPT), str(OUT_DIR / req.pack_id), "--ignore-pack", req.pack_id]
            if req.ignore_pack and req.ignore_pack != req.pack_id:
                dcmd.extend(["--ignore-pack", req.ignore_pack])
            cmds.append(dcmd)
        return cmds

    cmds = [
        [cli, "run", job_cfg],
        [cli, "post", raw_run, proc_cfg],
        [cli, "export", proc_run, exp_cfg],
    ]
    if req.dedup_mode != "off" and DEDUP_SCRIPT.exists():
        dcmd = ["python3", str(DEDUP_SCRIPT), str(OUT_DIR / req.pack_id)]
        if req.ignore_pack:
            dcmd.extend(["--ignore-pack", req.ignore_pack])
        cmds.append(dcmd)
    return cmds


def _run_worker(job_id: str, cmds: list[list[str]], log_path: Path, abort_on_error: bool) -> None:
    log_path.parent.mkdir(parents=True, exist_ok=True)
    with _LOCK:
        with _db() as conn:
            conn.execute("UPDATE jobs SET status = ? WHERE id = ?", ("running", job_id))
            conn.commit()
    rc = 0
    try:
        with log_path.open("w", encoding="utf-8") as lf:
            for idx, args in enumerate(cmds, 1):
                lf.write(f"[{_now_iso()}] STEP {idx}/{len(cmds)}: {' '.join(args)}\n")
                lf.flush()
                proc = subprocess.Popen(args, cwd=str(APP_ROOT), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1)
                assert proc.stdout is not None
                for line in proc.stdout:
                    lf.write(line)
                    lf.flush()
                step_rc = proc.wait()
                lf.write(f"[{_now_iso()}] STEP {idx} EXIT {step_rc}\n")
                if step_rc != 0:
                    rc = step_rc
                    if abort_on_error or len(cmds) == 1:
                        break
    except Exception as exc:
        with log_path.open("a", encoding="utf-8") as lf:
            lf.write(f"\n[{_now_iso()}] ERROR {exc}\n")
        rc = 1
    status = "completed" if rc == 0 else "failed"
    with _LOCK:
        with _db() as conn:
            conn.execute("UPDATE jobs SET status = ?, exit_code = ? WHERE id = ?", (status, rc, job_id))
            conn.commit()


def _safe_resolve_under(base: Path, rel: str) -> Path:
    base_res = base.resolve()
    target = (base_res / rel.lstrip("/")).resolve()
    if target != base_res and base_res not in target.parents:
        raise HTTPException(status_code=400, detail="Invalid path")
    return target


@app.get("/", response_class=HTMLResponse)
def index() -> HTMLResponse:
    return HTMLResponse(Path(__file__).with_name("index.html").read_text(encoding="utf-8"))


@app.get("/api/health")
def health() -> dict[str, Any]:
    return {
        "ok": True,
        "work_dir": str(APP_ROOT),
        "cpp_cli": str(CPP_CLI),
        "cpp_cli_exists": CPP_CLI.exists(),
        "raw_dir": str(RAW_DIR),
        "proc_dir": str(PROC_DIR),
        "out_dir": str(OUT_DIR),
        "db_path": str(DB_PATH),
    }


@app.get("/api/dsp/catalog")
def dsp_catalog() -> dict[str, Any]:
    schema_mods: list[dict[str, Any]] = []
    if CPP_CLI.exists():
        res = subprocess.run([str(CPP_CLI), "schema"], cwd=str(APP_ROOT), capture_output=True, text=True, timeout=15)
        if res.returncode == 0:
            try:
                schema_mods = json.loads(res.stdout).get("modifiers", [])
            except Exception:
                schema_mods = []
    cat = _discover_dsp_catalog()
    return {"sources": cat["sources"], "effects": cat["effects"], "modules": cat["modules"], "cli_modifiers": schema_mods}


@app.post("/api/preview-command")
def preview_command(req: PipelineRequest) -> dict[str, Any]:
    cmds = _build_commands(req)
    return {"command": " && ".join(" ".join(c) for c in cmds), "commands": cmds}


@app.get("/api/jobs")
def list_jobs(limit: int = 50) -> list[dict[str, Any]]:
    with _db() as conn:
        rows = conn.execute("SELECT * FROM jobs ORDER BY created_at DESC LIMIT ?", (max(1, min(limit, 200)),)).fetchall()
    return [dict(r) for r in rows]


@app.get("/api/jobs/{job_id}/log")
def get_job_log(job_id: str) -> dict[str, Any]:
    with _db() as conn:
        row = conn.execute("SELECT * FROM jobs WHERE id = ?", (job_id,)).fetchone()
    if not row:
        raise HTTPException(status_code=404, detail="Job not found")
    lp = Path(row["log_path"])
    return {"id": job_id, "status": row["status"], "exit_code": row["exit_code"], "log": lp.read_text(encoding="utf-8", errors="replace") if lp.exists() else ""}


@app.post("/api/jobs")
def create_job(req: PipelineRequest) -> dict[str, Any]:
    job_id = uuid.uuid4().hex[:12]
    cmds = _build_commands(req)
    log_path = STAGING_DIR / f"{job_id}.log"
    record = {
        "id": job_id,
        "created_at": _now_iso(),
        "status": "queued",
        "action": req.action,
        "run_id": req.run_id,
        "pack_id": req.pack_id,
        "command": " && ".join(" ".join(c) for c in cmds),
        "log_path": str(log_path),
        "exit_code": None,
    }
    with _LOCK:
        with _db() as conn:
            conn.execute(
                "INSERT INTO jobs (id, created_at, status, action, run_id, pack_id, command, log_path, exit_code) VALUES (:id, :created_at, :status, :action, :run_id, :pack_id, :command, :log_path, :exit_code)",
                record,
            )
            conn.commit()
    threading.Thread(target=_run_worker, args=(job_id, cmds, log_path, req.abort_on_error), daemon=True).start()
    return record


PRESET_DIR = CONFIG_DIR / "presets"
PRESET_DIR.mkdir(parents=True, exist_ok=True)


def _resolve_config_target(name: str, allow_create: bool = False) -> tuple[str, Path]:
    raw = name.strip()
    is_preset = raw.startswith("presets/") or raw.startswith("preset:")
    clean = raw.removeprefix("preset:").removeprefix("presets/").strip()
    safe = Path(clean).name
    if not safe.endswith(".json"):
        safe = f"{safe}.json"
    if safe in {".", ".."} or "/" in safe or "\\" in safe:
        raise HTTPException(status_code=400, detail="Invalid config name")
    base = PRESET_DIR if is_preset else CONFIG_DIR
    target = base / safe
    if not allow_create and not target.is_file() and not is_preset and (PRESET_DIR / safe).is_file():
        target = PRESET_DIR / safe
        is_preset = True
    rel = f"presets/{safe}" if is_preset else safe
    return rel, target


@app.get("/api/configs")
def list_configs() -> list[str]:
    presets = [f"presets/{p.name}" for p in sorted(PRESET_DIR.glob("*.json"))]
    configs = [p.name for p in sorted(CONFIG_DIR.glob("*.json"))]
    return presets + configs


@app.get("/api/configs/{name:path}")
def read_config(name: str) -> dict[str, Any]:
    rel, target = _resolve_config_target(name)
    if not target.is_file():
        raise HTTPException(status_code=404, detail="Config not found")
    return {"name": rel, "content": target.read_text(encoding="utf-8")}


@app.post("/api/configs")
def create_config(req: ConfigSaveRequest) -> dict[str, Any]:
    rel, target = _resolve_config_target(req.name, allow_create=True)
    try:
        json.loads(req.content)
    except Exception as exc:
        raise HTTPException(status_code=400, detail=f"Invalid JSON: {exc}")
    if target.exists():
        raise HTTPException(status_code=409, detail="Config already exists")
    target.write_text(req.content, encoding="utf-8")
    return {"ok": True, "name": rel}


@app.put("/api/configs/{name:path}")
def write_config(name: str, req: ConfigSaveRequest) -> dict[str, Any]:
    rel, target = _resolve_config_target(name, allow_create=True)
    json.loads(req.content)
    target.write_text(req.content, encoding="utf-8")
    return {"ok": True, "name": rel}


@app.get("/api/exports")
def list_exports() -> list[dict[str, Any]]:
    if not OUT_DIR.exists():
        return []
    packs = []
    for p in sorted(OUT_DIR.iterdir(), key=lambda x: x.stat().st_mtime, reverse=True):
        if not p.is_dir():
            continue
        wav_count = sum(1 for f in p.rglob("*") if f.is_file() and f.suffix.lower() == ".wav")
        packs.append({"pack_id": p.name, "wav_count": wav_count, "has_manifest": (p / "pack_manifest.json").exists()})
    return packs


@app.get("/api/registry/dedup/{pack_id}")
def check_dedup(pack_id: str) -> dict[str, Any]:
    pack_dir = OUT_DIR / Path(pack_id).name
    if not pack_dir.is_dir():
        raise HTTPException(status_code=404, detail="Pack directory not found")
    res = subprocess.run(["python3", str(DEDUP_SCRIPT), str(pack_dir), "--ignore-pack", pack_dir.name], capture_output=True, text=True, timeout=30)
    try:
        payload = json.loads(res.stdout or "{}")
    except Exception:
        payload = {"raw_stdout": res.stdout, "stderr": res.stderr}
    payload["returncode"] = res.returncode
    return payload


@app.post("/api/registry/sync")
def sync_release(req: SyncReleaseRequest) -> dict[str, Any]:
    safe_pack = Path(req.pack_id).name
    pack_dir = OUT_DIR / safe_pack
    if not pack_dir.is_dir():
        raise HTTPException(status_code=404, detail="Pack directory not found")
    cmd = ["python3", str(SYNC_SCRIPT), str(pack_dir), "--pack-name", safe_pack]
    if getattr(req, "version", None):
        cmd.extend(["--version", str(req.version)])
    if getattr(req, "author", None):
        cmd.extend(["--author", str(req.author)])
    res = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
    return {"ok": res.returncode == 0, "returncode": res.returncode, "stdout": res.stdout, "stderr": res.stderr}


# BRAIN_ASSIST_ROUTES_V1 (optionaler Zusatz, Standalone bleibt unberuehrt)
import os as _os
from fastapi import Query as _Query

BRAIN_DSN = _os.getenv("SYNAPS_BRAIN_DSN", "dbname=synaps_brain user=synaps_brain host=/var/run/postgresql")

def _brain_query(sql: str, params: tuple = ()):
    try:
        import psycopg
        from psycopg.rows import dict_row
        with psycopg.connect(BRAIN_DSN, connect_timeout=3, row_factory=dict_row) as conn:
            with conn.cursor() as cur:
                cur.execute(sql, params)
                return True, (cur.fetchall() if cur.description else []), None
    except Exception as exc:
        return False, [], str(exc)

@app.get("/api/brain/suggest")
def brain_suggest(field: str = _Query(...), tag: str | None = None, limit: int = 12) -> dict[str, Any]:
    if tag:
        ok, rows, err = _brain_query(
            """
            SELECT id, field, value_json, tags, score, usage_count
            FROM assist.option_catalog
            WHERE field = %s AND %s = ANY(tags)
            ORDER BY score DESC, id DESC
            LIMIT %s
            """,
            (field, tag, limit),
        )
    else:
        ok, rows, err = _brain_query(
            """
            SELECT id, field, value_json, tags, score, usage_count
            FROM assist.option_catalog
            WHERE field = %s
            ORDER BY score DESC, id DESC
            LIMIT %s
            """,
            (field, limit),
        )
    if not ok:
        return {"ok": False, "fallback": True, "field": field, "items": [], "error": err}
    return {"ok": True, "fallback": False, "field": field, "items": rows}

@app.post("/api/brain/preset")
def brain_preset(payload: dict[str, Any]) -> dict[str, Any]:
    slug = Path(str(payload.get("slug") or "pack01_deep_techno")).name
    save_file = bool(payload.get("save_to_presets", True))
    ok, rows, err = _brain_query(
        "SELECT slug, label, tags, bundle_json FROM assist.preset_templates WHERE slug = %s",
        (slug,),
    )
    if not ok:
        return {"ok": False, "fallback": True, "slug": slug, "error": err}
    if not rows:
        raise HTTPException(status_code=404, detail="Brain preset template not found")
    row = rows[0]
    bundle = row["bundle_json"]
    saved_as = None
    if save_file:
        preset_dir = CONFIG_DIR / "presets"
        preset_dir.mkdir(parents=True, exist_ok=True)
        fname = f"brain_{slug}.json"
        (preset_dir / fname).write_text(json.dumps(bundle, indent=2) + "\n", encoding="utf-8")
        saved_as = f"presets/{fname}"
    return {"ok": True, "fallback": False, "slug": slug, "saved_as": saved_as, "bundle": bundle}
