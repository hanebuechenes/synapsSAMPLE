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


@app.get("/api/configs")
def list_configs() -> list[str]:
    return sorted(p.name for p in CONFIG_DIR.glob("*.json"))


@app.get("/api/configs/{name}")
def read_config(name: str) -> dict[str, Any]:
    target = CONFIG_DIR / Path(name).name
    if not target.is_file():
        raise HTTPException(status_code=404, detail="Config not found")
    return {"name": target.name, "content": target.read_text(encoding="utf-8")}



@app.post("/api/configs")
def create_config(req: ConfigSaveRequest) -> dict[str, Any]:
    safe = Path(req.name).name
    if not safe.endswith(".json"):
        safe = f"{safe}.json"
    if safe in {".", ".."} or "/" in safe or "\\" in safe:
        raise HTTPException(status_code=400, detail="Invalid config name")
    try:
        json.loads(req.content)
    except Exception as exc:
        raise HTTPException(status_code=400, detail=f"Invalid JSON: {exc}")
    target = CONFIG_DIR / safe
    if target.exists():
        raise HTTPException(status_code=409, detail="Config already exists")
    target.write_text(req.content, encoding="utf-8")
    return {"ok": True, "name": safe}

@app.put("/api/configs/{name}")
def write_config(name: str, req: ConfigSaveRequest) -> dict[str, Any]:
    safe = Path(name).name
    if not safe.endswith(".json"):
        raise HTTPException(status_code=400, detail="Only .json allowed")
    json.loads(req.content)
    (CONFIG_DIR / safe).write_text(req.content, encoding="utf-8")
    return {"ok": True, "name": safe}


@app.get("/api/library/{stage}")
def list_library(stage: str) -> list[dict[str, Any]]:
    roots = {"raw": RAW_DIR, "processed": PROC_DIR, "exports": OUT_DIR}
    if stage not in roots:
        raise HTTPException(status_code=400, detail="Unknown stage")
    base = roots[stage]
    if not base.exists():
        return []
    return [{"stage": stage, "rel_path": str(f.relative_to(base)), "size": f.stat().st_size, "ext": f.suffix.lower()} for f in sorted(base.rglob("*")) if f.is_file()][:500]


@app.get("/api/library/{stage}/file")
def stream_library_file(stage: str, path: str) -> FileResponse:
    roots = {"raw": RAW_DIR, "processed": PROC_DIR, "exports": OUT_DIR}
    if stage not in roots:
        raise HTTPException(status_code=400, detail="Unknown stage")
    target = _safe_resolve_under(roots[stage], path)
    if not target.is_file():
        raise HTTPException(status_code=404, detail="File not found")
    media = "audio/wav" if target.suffix.lower() == ".wav" else "text/plain; charset=utf-8"
    if target.suffix.lower() == ".json":
        media = "application/json"
    return FileResponse(str(target), media_type=media)



@app.get("/api/packs/{pack_id}")
def get_pack_details(pack_id: str) -> dict[str, Any]:
    safe_name = Path(pack_id).name
    pack_dir = OUT_DIR / safe_name
    if not pack_dir.is_dir():
        raise HTTPException(status_code=404, detail="Pack directory not found")

    files: list[dict[str, Any]] = []
    for f in sorted(pack_dir.rglob("*")):
        if not f.is_file():
            continue
        rel = str(f.relative_to(pack_dir))
        parts = f.relative_to(pack_dir).parts
        target = parts[0] if len(parts) > 1 and parts[0] in ("ableton_live", "mpc_x") else "root"
        files.append({
            "rel_path": rel,
            "target": target,
            "size": f.stat().st_size,
            "ext": f.suffix.lower(),
            "is_audio": f.suffix.lower() in {".wav", ".flac", ".aif", ".aiff", ".ogg"},
        })

    manifest_path = pack_dir / "pack_manifest.json"
    manifest: dict[str, Any] = {}
    if manifest_path.is_file():
        try:
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        except Exception:
            manifest = {}

    tracklist_path = pack_dir / "TRACKLIST.csv"
    tracklist = tracklist_path.read_text(encoding="utf-8", errors="replace") if tracklist_path.is_file() else ""

    return {
        "pack_id": safe_name,
        "manifest": manifest,
        "tracklist": tracklist,
        "files": files,
    }


@app.get("/api/packs/{pack_id}/file")
def stream_pack_file(pack_id: str, path: str) -> FileResponse:
    safe_name = Path(pack_id).name
    pack_dir = OUT_DIR / safe_name
    if not pack_dir.is_dir():
        raise HTTPException(status_code=404, detail="Pack directory not found")
    target = _safe_resolve_under(pack_dir, path)
    if not target.is_file():
        raise HTTPException(status_code=404, detail="File not found")
    ext = target.suffix.lower()
    media = "application/octet-stream"
    if ext == ".wav":
        media = "audio/wav"
    elif ext == ".flac":
        media = "audio/flac"
    elif ext == ".ogg":
        media = "audio/ogg"
    elif ext == ".json":
        media = "application/json"
    elif ext in {".csv", ".txt"}:
        media = "text/plain; charset=utf-8"
    return FileResponse(str(target), media_type=media)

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
    pack_dir = OUT_DIR / Path(req.pack_id).name
    if not pack_dir.is_dir():
        raise HTTPException(status_code=404, detail="Pack directory not found")
    res = subprocess.run(["python3", str(SYNC_SCRIPT), str(pack_dir)], capture_output=True, text=True, timeout=60)
    return {"ok": res.returncode == 0, "returncode": res.returncode, "stdout": res.stdout, "stderr": res.stderr}
