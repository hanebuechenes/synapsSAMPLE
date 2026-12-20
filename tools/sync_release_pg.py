#!/usr/bin/env python3
from __future__ import annotations
import argparse, hashlib, json, sys
from pathlib import Path
import psycopg

AUDIO_EXTS = {".wav", ".flac", ".aif", ".aiff", ".ogg"}
MIDI_EXTS = {".mid", ".midi"}

def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with p.open("rb") as f:
        for chunk in iter(lambda: f.read(1048576), b""):
            h.update(chunk)
    return h.hexdigest()

def infer_kind_cat(rel: Path) -> tuple[str, str]:
    ext = rel.suffix.lower()
    if ext in MIDI_EXTS:
        return "midi", rel.parent.name or "MIDI"
    parts = [x.lower() for x in rel.parts]
    if any("loop" in x for x in parts):
        return "loop", rel.parent.name or "Loops"
    if any("stem" in x or "multi" in x for x in parts):
        return "stem", rel.parent.name or "Stems"
    return "one_shot", rel.parent.name or "One_Shots"

def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("pack_dir", type=Path)
    ap.add_argument("--author", default="SynapsLabs")
    ap.add_argument("--pack-name", required=True)
    ap.add_argument("--version", default="1.0.0")
    ap.add_argument("--profile", default="sample_pack")
    ap.add_argument("--dsn", default="dbname=synaps_brain user=synaps_brain host=/var/run/postgresql")
    args = ap.parse_args()

    if not args.pack_dir.is_dir():
        sys.exit(f"Ordner fehlt: {args.pack_dir}")

    files = [
        p for p in sorted(args.pack_dir.rglob("*"))
        if p.is_file() and p.suffix.lower() in (AUDIO_EXTS | MIDI_EXTS)
    ]

    with psycopg.connect(args.dsn) as conn:
        with conn.cursor() as cur:
            cur.execute(
                """
                INSERT INTO registry.releases (author, pack_name, version, profile)
                VALUES (%s, %s, %s, %s)
                ON CONFLICT (author, pack_name, version, profile)
                DO UPDATE SET profile = EXCLUDED.profile
                RETURNING id
                """,
                (args.author, args.pack_name, args.version, args.profile),
            )
            release_id = cur.fetchone()[0]
            cur.execute("DELETE FROM registry.published_assets WHERE release_id = %s", (release_id,))

            rows = []
            for p in files:
                rel = p.relative_to(args.pack_dir)
                kind, cat = infer_kind_cat(rel)
                char = "Wet" if "wet" in p.stem.lower() else "Dry"
                rows.append((release_id, sha256_file(p), kind, cat, char, str(rel)))

            cur.executemany(
                """
                INSERT INTO registry.published_assets
                    (release_id, sha256, kind, category, character_tag, exported_rel_path)
                VALUES (%s, %s, %s, %s, %s, %s)
                """,
                rows,
            )
        conn.commit()
    print(f"Release #{release_id} gesynct: {len(rows)} Assets in registry.published_assets")

if __name__ == "__main__":
    main()
