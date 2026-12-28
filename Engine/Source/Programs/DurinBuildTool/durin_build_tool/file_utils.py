"""File operations shared by DBT planners and publishers."""
import hashlib
from pathlib import Path


def file_sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        while chunk := stream.read(1024 * 1024):
            digest.update(chunk)
    return digest.hexdigest()


def write_if_changed(path: Path, content: str, *, newline: str = "\n") -> None:
    """Replace generated text atomically, retaining its timestamp when unchanged."""
    data = content.replace("\n", newline).encode("utf-8")
    if path.is_file() and path.read_bytes() == data:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(path.name + ".tmp")
    temporary.write_bytes(data)
    temporary.replace(path)
