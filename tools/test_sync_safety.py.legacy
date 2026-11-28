#!/usr/bin/env python3
"""Regression tests: incomplete guest trees must never erase the host checkout."""
from __future__ import annotations
import importlib.util
import tempfile
from pathlib import Path
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parent.parent
SPEC = importlib.util.spec_from_file_location("ipsfs_sync", ROOT / "tools" / "ipsfs_sync.py")
assert SPEC and SPEC.loader
sync = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(sync)


def put_tree(project: Path, files: dict[str, bytes]) -> None:
    for rel, data in files.items():
        target = project / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)


def image_from_guest_tree(image: Path, files: dict[str, bytes]) -> None:
    tree = {"/src/IPSOS/" + rel: data for rel, data in files.items()}
    image.write_bytes(bytes((sync.START_LBA + sync.V3_BLOCKS) * sync.SECTOR))
    sync.rebuild_v3(image, tree)


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="ipsos-sync-safety-") as temp:
        base = Path(temp)
        project = base / "project"
        image = base / "ipsos.img"
        full = {
            "Buildfile": b"CC src/apps/a.c\nCC src/kernel/k.c\nH src/include/a.h\n",
            "src/apps/a.c": b"int app(void){return 1;}\n",
            "src/kernel/k.c": b"int kernel(void){return 2;}\n",
            "src/include/a.h": b"int app(void);\n",
            "README.md": b"host and guest source fixture\n",
        }
        put_tree(project, full)

        # A partial host checkout must not overwrite an existing complete image.
        image_from_guest_tree(image, full)
        before_image = image.read_bytes()
        missing_host_file = project / "src/kernel/k.c"
        saved_host_file = missing_host_file.read_bytes()
        missing_host_file.unlink()
        try:
            sync.command_to(SimpleNamespace(image=str(image), project=str(project), force=True))
        except ValueError as exc:
            if "host source tree is incomplete" not in str(exc):
                raise
        else:
            raise AssertionError("partial host checkout was incorrectly staged")
        assert image.read_bytes() == before_image, "partial host sync modified the image"
        missing_host_file.write_bytes(saved_host_file)

        # A guest image that contains only the apps subtree must be rejected
        # before even one host file is changed or deleted.
        partial = {
            "Buildfile": b"CC src/apps/a.c\nCC src/kernel/k.c\nH src/include/a.h\n",
            "src/apps/a.c": b"int app(void){return 9;}\n",
        }
        image_from_guest_tree(image, partial)
        try:
            sync.command_from(SimpleNamespace(image=str(image), project=str(project), prune=False))
        except ValueError as exc:
            if "incomplete" not in str(exc):
                raise
        else:
            raise AssertionError("partial guest tree was incorrectly accepted")
        assert (project / "src/kernel/k.c").read_bytes() == full["src/kernel/k.c"]
        assert (project / "README.md").read_bytes() == full["README.md"]

        # A complete guest tree may update files, but normal sync keeps host-only
        # files even if they are absent from the guest tree.
        complete_guest = dict(full)
        complete_guest["src/apps/a.c"] = b"int app(void){return 7;}\n"
        complete_guest.pop("README.md")
        image_from_guest_tree(image, complete_guest)
        sync.command_from(SimpleNamespace(image=str(image), project=str(project), prune=False))
        assert (project / "src/apps/a.c").read_bytes() == complete_guest["src/apps/a.c"]
        assert (project / "README.md").exists(), "normal sync deleted host-only README"

        # Explicit prune is allowed only after the complete manifest validates.
        sync.command_from(SimpleNamespace(image=str(image), project=str(project), prune=True))
        assert not (project / "README.md").exists(), "explicit prune did not remove host-only README"
        print("SYNC SAFETY TEST PASSED: incomplete host and guest trees rejected; default import non-destructive; explicit prune validated")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
