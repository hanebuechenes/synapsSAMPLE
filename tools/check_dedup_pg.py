#!/usr/bin/env python3
from __future__ import annotations
import argparse, hashlib, json, sys
from pathlib import Path
import psycopg

EXTS = {".wav", ".flac", ".aif", ".aiff", ".ogg", ".mid", ".midi"}

def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("target_dir", type=Path)
    ap.add_argument("--dsn", default="dbname=synaps_brain user=synaps_brain host=/var/run/postgresql")
    ap.add_argument("--ignore-pack", action="append", default=[], help="Pack-Name von Konflikten ausnehmen")
    args = ap.parse_args()

    if not args.target_dir.exists():
        print(json.dumps({"checked": 0, "conflicts": [], "note": "missing_dir"}))
        sys.exit(0)

    hashes: dict[str, list[str]] = {}
    for p in sorted(args.target_dir.rglob("*")):
        if p.is_file() and p.suffix.lower() in EXTS:
            h = hashlib.sha256()
            with p.open("rb") as f:
                for chunk in iter(lambda: f.read(1048576), b""):
                    h.update(chunk)
            hashes.setdefault(h.hexdigest(), []).append(str(p.relative_to(args.target_dir)))

    if not hashes:
        print(json.dumps({"checked": 0, "conflicts": []}))
        sys.exit(0)

    with psycopg.connect(args.dsn) as conn:
        rows = conn.execute(
            """
            SELECT a.sha256, r.pack_name, r.version, a.exported_rel_path
            FROM registry.published_assets a
            JOIN registry.releases r ON r.id = a.release_id
            WHERE a.sha256 = ANY(%s)
            """,
            (list(hashes.keys()),),
        ).fetchall()

    ignored = set(args.ignore_pack)
    conflicts = []
    for h, pack, ver, rel in rows:
        if pack in ignored:
            continue
        for cand in hashes[h]:
            conflicts.append({
                "candidate": cand,
                "sha256": h,
                "pack_name": pack,
                "version": ver,
                "published_path": rel,
            })

    print(json.dumps({"checked": len(hashes), "conflicts": conflicts}, indent=2))

if __name__ == "__main__":
    main()
