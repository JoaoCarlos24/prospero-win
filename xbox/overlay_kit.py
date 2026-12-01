#!/usr/bin/env python3
"""Put rebuilt files into an unpacked Playden kit and make its manifest agree again.

Usage: overlay_kit.py KIT REPLACEMENT...   where REPLACEMENT is <path in kit>=<new file>

Playden admits any kit whose manifest.json lists exactly its files with their size, mode
and SHA-256 and whose files_sha256 is the digest of that canonical list. Files that carry
other files' digests (runtime-inventory.json, variant identities) are updated by replacing
each old digest with the new one wherever it occurs, repeated until nothing changes.
"""
import hashlib
import json
import os
import pathlib
import shutil
import sys


def sha256(path: pathlib.Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def main() -> int:
    kit = pathlib.Path(sys.argv[1]).resolve()
    manifest_path = kit / "manifest.json"
    replacements = [item.split("=", 1) for item in sys.argv[2:]]
    changed: dict[str, str] = {}  # old digest -> new digest
    for relative, source in replacements:
        target = kit / relative
        if not target.is_file():
            raise SystemExit(f"{relative} is not in the kit")
        old = sha256(target)
        mode = target.stat().st_mode & 0o7777
        shutil.copyfile(source, target)
        os.chmod(target, mode)
        new = sha256(target)
        if old != new:
            changed[old] = new
        print(f"replaced {relative}: {old[:12]} -> {new[:12]}")

    # Cascade: any JSON file in the kit that names an old digest gets the new one.
    json_files = [p for p in kit.rglob("*.json") if p != manifest_path and p.is_file()]
    pending = dict(changed)
    while pending:
        next_round: dict[str, str] = {}
        for path in json_files:
            text = path.read_text(encoding="utf-8")
            updated = text
            for old, new in pending.items():
                updated = updated.replace(old, new)
            if updated != text:
                old_digest = sha256(path)
                mode = path.stat().st_mode & 0o7777
                path.write_text(updated, encoding="utf-8")
                os.chmod(path, mode)
                new_digest = sha256(path)
                next_round[old_digest] = new_digest
                print(f"updated digests in {path.relative_to(kit)}")
        changed.update(next_round)
        pending = next_round

    manifest_text = manifest_path.read_text(encoding="utf-8")
    for old, new in changed.items():
        manifest_text = manifest_text.replace(old, new)
    manifest = json.loads(manifest_text)
    canonical = ""
    for entry in manifest["files"]:
        path = kit / entry["path"]
        entry["size"] = path.stat().st_size
        entry["sha256"] = sha256(path)
        entry["mode"] = format(path.stat().st_mode & 0o7777, "04o")
        canonical += f'{entry["path"]}\t{entry["size"]}\t{entry["sha256"]}\t{entry["mode"]}\n'
    manifest["files_sha256"] = hashlib.sha256(canonical.encode()).hexdigest()
    listed = {entry["path"] for entry in manifest["files"]}
    actual = {str(p.relative_to(kit)) for p in kit.rglob("*") if p.is_file() and p != manifest_path}
    if listed != actual:
        raise SystemExit(f"kit file set differs from the manifest: {sorted(listed ^ actual)[:10]}")
    manifest_path.write_text(json.dumps(manifest, indent=1, sort_keys=False) + "\n", encoding="utf-8")
    print("manifest sha256", sha256(manifest_path))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
