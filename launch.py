"""DirectDrive Solo 14. Terminal and Finder entry point."""

import subprocess as sp
import sys
from pathlib import Path

PICK = """
set msg to "Choose a local MP4 or Solo 14 archive (.dd14). Keep your originals and backups."
set mediaFile to choose file with prompt msg
return POSIX path of mediaFile
"""
PACK = """
set msg to "Quick uses short groups for faster previews. Dense favors smaller files. Both check the complete movie. Keep your original."
return button returned of (display dialog msg with title "DirectDrive Solo 14" buttons {"Cancel", "Dense", "Quick"} default button "Quick" cancel button "Cancel")
"""
OPEN = """
set selectedAction to choose from list {"Preview", "Buffered Preview", "Verify", "Restore"} with title "DirectDrive Solo 14" with prompt "Preview streams directly. Buffered Preview verifies and loads up to 128 MiB into memory before playing. Keep Terminal open. Restore creates an MP4." default items {"Preview"}
if selectedAction is false then return "cancel"
return item 1 of selectedAction
"""


def ask(script):
    out = sp.run(["/usr/bin/osascript", "-e", script], capture_output=True, text=True)
    if "-128" in out.stderr or out.stdout.strip() == "cancel":
        raise SystemExit(0)
    if out.returncode:
        raise RuntimeError(out.stderr.strip())
    return out.stdout.rstrip("\n")


def choose():
    path = Path(ask(PICK))
    if path.suffix.lower() == ".mp4":
        return ask(PACK).lower(), path
    if path.suffix.lower() == ".dd14":
        return ask(OPEN).lower(), path
    if path.suffix.lower() in (".dds", ".dd3", ".dd4", ".dd5", ".dd6", ".dd7", ".dd8", ".dd9", ".dd10", ".dd11", ".dd12", ".dd13"):
        raise ValueError(
            "Open this file with its original Solo launcher. Use Solo 13 for .dd13, Solo 12 for .dd12, Solo 11 for .dd11, Solo 10 for .dd10, Solo 9 for .dd9, Solo 8 for .dd8, Solo 7 for .dd7, Solo 6 for .dd6, Solo 5 for .dd5, Solo 4 for .dd4 and Solo 3 for .dd3."
        )
    raise ValueError("Choose an MP4 or .dd14 file.")


def act(action, path):
    from solo import pack, Reader

    if action in ("pack", "quick", "dense"):
        mode = "dense" if action == "dense" else "quick"
        out = path.with_name(path.stem + " - " + mode.title() + ".dd14")
        print("Packing and verifying all groups in", mode, "mode…", flush=True)
        pack(path, out, mode)
        saved = path.stat().st_size - out.stat().st_size
        print(f"Archive is {saved:,} bytes smaller ({saved/path.stat().st_size:.2%}).")
        print("Verified and saved", out)
    elif action == "verify":
        print("Checking all groups and the full movie…", flush=True)
        Reader(path).verify()
        print("Verified all movie bytes. No MP4 written.")
    elif action == "restore":
        out = path.with_name(path.stem + " - Restored.mp4")
        Reader(path).restore(out)
        print("Verified and restored", out)
    elif action in ("preview", "buffered preview", "buffered"):
        from preview import play

        play(path, buffered=action != "preview")
    else:
        raise ValueError("Unknown action.")


if __name__ == "__main__":
    print("DirectDrive Solo 14   /   Experimental H.264 storage")
    print("Use trusted files on a local disk. Keep originals and backups.")
    try:
        if sys.version_info < (3, 11):
            raise RuntimeError("Python 3.11 or later is required.")
        args = (sys.argv[1], Path(sys.argv[2])) if len(sys.argv) == 3 else choose()
        act(*args)
    except Exception as exc:
        print("Stopped.", exc, file=sys.stderr)
        sys.exit(1)
