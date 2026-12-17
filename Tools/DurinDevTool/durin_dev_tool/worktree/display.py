"""Worktree listing shared with the optional terminal launcher."""

from typing import Sequence

from ..context import CommandIO
from .models import Worktree


def display_worktrees(worktrees: Sequence[Worktree], *, command_io: CommandIO) -> None:
    command_io.out(f"Durin worktrees ({len(worktrees)}):")
    for worktree in worktrees:
        branch = worktree.branch or "detached"
        locked = " [locked]" if worktree.locked else ""
        command_io.out(f"  [{branch}] {worktree.path}{locked}")
