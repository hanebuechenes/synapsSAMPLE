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
CLI_BIN = Path(os.environ.get("SYNAPS_SAMPLE_CLI", "/usr/local/bin/synapsSAMPLE"))
RAW_DIR = Path(os.environ.get("SYNAPS_SAMPLE_RAW_DIR", str(APP_ROOT / "01_raw")))
PROC_DIR = Path(os.environ.get("SYNAPS_SAMPLE_PROC_DIR", str(APP_ROOT / "02_processed")))
OUT_DIR = Path(os.environ.get("SYNAPS_SAMPLE_OUT_DIR", str(APP_ROOT / "04_exports")))
STAGING_DIR = Path(os.environ.get("SYNAPS_SAMPLE_STAGING_DIR", str(APP_ROOT / "staging")))
DB_PATH = Path(os.environ.get("SYNAPS_SAMPLE_JOBS_DB", str(APP_ROOT / "data" / "web_jobs.sqlite")))
DEDUP_SCRIPT = APP_ROOT / "tools" / "check_dedup_pg.py"

for d in (RAW_DIR, PROC_DIR, OUT_DIR, STAGING_DIR, DB_PATH.parent):
    d.mkdir(parents=True, exist_ok=True)

app = FastAPI(title="SynapsLabs synapsSAMPLE Web Console", version="2.0.0")
_LOCK = threading.Lock()


class JobRequest(BaseModel):
    engine: str = Field(default="dub_chord")
    profile: str = Field(default="sample_pack")
    pack_name: str = Field(default="Wasser_Wasser")
    prefix: str = Field(default="SL")
    count: int = Field(default=8, ge=1, le=256)
    bpm: int = Field(default=124, ge=40, le=240)
    musical_key: str = Field(default="Fm")
    seed: int | None = None
    dedup_mode: str = Field(default="block", pattern="^(block|warn|off)$")
    ignore_pack: str | None = None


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
                engine TEXT NOT NULL,
                profile TEXT NOT NULL,
                pack_name TEXT NOT NULL,
                prefix TEXT NOT NULL,
                count INTEGER NOT NULL,
                bpm INTEGER NOT NULL,
                musical_key TEXT NOT NULL,
                seed INTEGER,
                dedup_mode TEXT NOT NULL,
                command TEXT NOT NULL,
                log_path TEXT NOT NULL,
                exit_code INTEGER
            )
            """
        )
        conn.commit()


_init_db()


def _build_args(req: JobRequest, job_id: str) -> list[str]:
    job_staging = STAGING_DIR / job_id
    args = [
        str(CLI_BIN),
        "generate",
        "--engine", req.engine,
        "--profile", req.profile,
        "--pack-name", req.pack_name,
        "--prefix", req.prefix,
        "--count", str(req.count),
        "--staging-dir", str(job_staging),
        "--out-dir", str(OUT_DIR),
        "--dedup-mode", req.dedup_mode,
        "--bpm", str(req.bpm),
        "--key", req.musical_key,
    ]
    if req.seed is not None:
        args.extend(["--seed", str(req.seed)])
    if req.ignore_pack:
        args.extend(["--ignore-pack", req.ignore_pack])
    return args


def _run_job_worker(job_id: str, args: list[str], log_path: Path) -> None:
    log_path.parent.mkdir(parents=True, exist_ok=True)
    with _LOCK:
        with _db() as conn:
            conn.execute("UPDATE jobs SET status = ? WHERE id = ?", ("running", job_id))
            conn.commit()

    rc = 1
    try:
        with log_path.open("w", encoding="utf-8") as lf:
            lf.write(f"[{_now_iso()}] START {' '.join(args)}\n")
            lf.flush()
            proc = subprocess.Popen(
                args,
                cwd=str(APP_ROOT),
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                bufsize=1,
            )
            assert proc.stdout is not None
            for line in proc.stdout:
                lf.write(line)
                lf.flush()
            rc = proc.wait()
            lf.write(f"\n[{_now_iso()}] EXIT {rc}\n")
    except Exception as exc:
        with log_path.open("a", encoding="utf-8") as lf:
            lf.write(f"\n[{_now_iso()}] ERROR {exc}\n")
        rc = 1

    status = "completed" if rc == 0 else "failed"
    with _LOCK:
        with _db() as conn:
            conn.execute(
                "UPDATE jobs SET status = ?, exit_code = ? WHERE id = ?",
                (status, rc, job_id),
            )
            conn.commit()


@app.get("/", response_class=HTMLResponse)
def index() -> HTMLResponse:
    html_file = Path(__file__).with_name("index.html")
    return HTMLResponse(html_file.read_text(encoding="utf-8"))


@app.get("/api/health")
def health() -> dict[str, Any]:
    return {
        "ok": True,
        "work_dir": str(APP_ROOT),
        "cli_bin": str(CLI_BIN),
        "cli_exists": CLI_BIN.exists(),
        "out_dir": str(OUT_DIR),
        "staging_dir": str(STAGING_DIR),
        "db_path": str(DB_PATH),
    }


@app.post("/api/preview-command")
def preview_command(req: JobRequest) -> dict[str, Any]:
    args = _build_args(req, "preview")
    return {"command": " ".join(args), "args": args}


@app.get("/api/jobs")
def list_jobs(limit: int = 50) -> list[dict[str, Any]]:
    with _db() as conn:
        rows = conn.execute(
            "SELECT * FROM jobs ORDER BY created_at DESC LIMIT ?",
            (max(1, min(limit, 200)),),
        ).fetchall()
    return [dict(r) for r in rows]


@app.get("/api/jobs/{job_id}")
def get_job(job_id: str) -> dict[str, Any]:
    with _db() as conn:
        row = conn.execute("SELECT * FROM jobs WHERE id = ?", (job_id,)).fetchone()
    if not row:
        raise HTTPException(status_code=404, detail="Job not found")
    return dict(row)


@app.get("/api/jobs/{job_id}/log")
def get_job_log(job_id: str) -> dict[str, Any]:
    with _db() as conn:
        row = conn.execute("SELECT * FROM jobs WHERE id = ?", (job_id,)).fetchone()
    if not row:
        raise HTTPException(status_code=404, detail="Job not found")
    log_path = Path(row["log_path"])
    content = log_path.read_text(encoding="utf-8", errors="replace") if log_path.exists() else ""
    return {"id": job_id, "status": row["status"], "exit_code": row["exit_code"], "log": content}


@app.post("/api/jobs")
def create_job(req: JobRequest) -> dict[str, Any]:
    job_id = uuid.uuid4().hex[:12]
    args = _build_args(req, job_id)
    log_path = STAGING_DIR / f"{job_id}.log"
    created_at = _now_iso()

    record = {
        "id": job_id,
        "created_at": created_at,
        "status": "queued",
        "engine": req.engine,
        "profile": req.profile,
        "pack_name": req.pack_name,
        "prefix": req.prefix,
        "count": req.count,
        "bpm": req.bpm,
        "musical_key": req.musical_key,
        "seed": req.seed,
        "dedup_mode": req.dedup_mode,
        "command": " ".join(args),
        "log_path": str(log_path),
        "exit_code": None,
    }

    with _LOCK:
        with _db() as conn:
            conn.execute(
                """
                INSERT INTO jobs (
                    id, created_at, status, engine, profile, pack_name, prefix,
                    count, bpm, musical_key, seed, dedup_mode, command, log_path, exit_code
                ) VALUES (
                    :id, :created_at, :status, :engine, :profile, :pack_name, :prefix,
                    :count, :bpm, :musical_key, :seed, :dedup_mode, :command, :log_path, :exit_code
                )
                """,
                record,
            )
            conn.commit()

    t = threading.Thread(target=_run_job_worker, args=(job_id, args, log_path), daemon=True)
    t.start()
    return record


@app.get("/api/exports")
def list_exports() -> list[dict[str, Any]]:
    if not OUT_DIR.exists():
        return []
    packs: list[dict[str, Any]] = []
    for p in sorted(OUT_DIR.iterdir(), key=lambda x: x.stat().st_mtime, reverse=True):
        if not p.is_dir():
            continue
        manifest_path = p / "pack_manifest.json"
        manifest: dict[str, Any] = {}
        if manifest_path.exists():
            try:
                manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            except Exception:
                manifest = {}
        wav_count = sum(1 for f in p.rglob("*") if f.is_file() and f.suffix.lower() == ".wav")
        packs.append(
            {
                "pack_id": p.name,
                "path": str(p),
                "wav_count": wav_count,
                "exported_count": manifest.get("exported_count", wav_count),
                "created_at_utc": manifest.get("created_at_utc"),
                "has_tracklist": (p / "TRACKLIST.csv").exists(),
            }
        )
    return packs


@app.get("/api/exports/{pack_id}/manifest")
def export_manifest(pack_id: str) -> FileResponse:
    safe_name = Path(pack_id).name
    target = OUT_DIR / safe_name / "pack_manifest.json"
    if not target.is_file():
        raise HTTPException(status_code=404, detail="Manifest not found")
    return FileResponse(str(target), media_type="application/json")


@app.get("/api/registry/dedup/{pack_id}")
def check_dedup(pack_id: str) -> dict[str, Any]:
    safe_name = Path(pack_id).name
    pack_dir = OUT_DIR / safe_name
    if not pack_dir.is_dir():
        raise HTTPException(status_code=404, detail="Pack directory not found")
    if not DEDUP_SCRIPT.is_file():
        raise HTTPException(status_code=500, detail="check_dedup_pg.py missing")
    res = subprocess.run(
        ["python3", str(DEDUP_SCRIPT), str(pack_dir), "--ignore-pack", safe_name],
        capture_output=True,
        text=True,
        timeout=30,
    )
    try:
        payload = json.loads(res.stdout or "{}")
    except Exception:
        payload = {"raw_stdout": res.stdout, "stderr": res.stderr}
    payload["returncode"] = res.returncode
    return payload
