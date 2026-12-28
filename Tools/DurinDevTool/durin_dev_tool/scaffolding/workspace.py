from __future__ import annotations

import os
import re
from collections.abc import Iterator
from dataclasses import dataclass
from pathlib import Path

from durin_build.descriptor_context import DescriptorContext
from durin_build.json_contract import SCHEMA_DIR

from ..workspace.descriptors import (
    ProjectDescriptor,
    WorkspaceDescriptors,
    read_project_descriptor,
    assemble_workspace_descriptors,
)
from ..workspace.manifest import read_workspace_manifest
from ..errors import DevToolError


ADD_SUBDIRECTORY_PATTERN = re.compile(
    r"(?im)^[ \t]*add_subdirectory[ \t]*\([ \t]*"
    r"(?:\"([^\"]+)\"|'([^']+)'|([^)'\" \t\r\n]+))"
)
SKIPPED_CMAKE_DIRS = {".git", "build", "external", "intermediate"}
PROJECT_OUTPUT_DIRS = {"binaries", "deriveddatacache", "saved"}
CMAKE_FILENAME = os.path.normcase("CMakeLists.txt")
CMAKE_TARGET_PATTERN = re.compile(
    r"(?im)^[ \t]*(?:add_durin_module|add_library|add_executable)[ \t]*"
    r"\([ \t]*[\"']?([^\"') \t\r\n]+)"
)


@dataclass(frozen=True)
class WorkspaceProject:
    descriptor: ProjectDescriptor
    root: Path
    cmake_registration: str


@dataclass(frozen=True)
class WorkspaceDiscovery:
    root: Path
    root_cmake: Path
    projects: tuple[WorkspaceProject, ...]
    root_cmake_text: str
    descriptors: WorkspaceDescriptors


def relative_display(path: Path, root: Path) -> str:
    try:
        return path.relative_to(root).as_posix()
    except ValueError:
        return str(path)


def resolved_within(path: Path, root: Path) -> bool:
    try:
        path.resolve().relative_to(root.resolve())
    except ValueError:
        return False
    return True


def require_contained_path(path: Path, root: Path, *, label: str) -> Path:
    candidate = path if path.is_absolute() else root / path
    resolved = candidate.resolve()
    if not resolved_within(resolved, root):
        raise DevToolError(f'{label} must stay inside "{root.resolve()}": "{resolved}".')
    return resolved


def parse_cmake_values(pattern: re.Pattern[str], content: str) -> tuple[str, ...]:
    values = []
    for match in pattern.finditer(content):
        value = next(group for group in match.groups() if group is not None)
        values.append(value.replace("\\", "/").rstrip("/"))
    return tuple(values)


def check_balanced_cmake(content: str, path: Path) -> None:
    depth = 0
    quoted = False
    escaped = False
    for character in content:
        if escaped:
            escaped = False
            continue
        if character == "\\":
            escaped = quoted
            continue
        if character == '"':
            quoted = not quoted
        elif not quoted and character == "(":
            depth += 1
        elif not quoted and character == ")":
            depth -= 1
            if depth < 0:
                break
    if quoted or depth != 0:
        raise DevToolError(f'CMake file has unbalanced syntax: "{path}".')


def discover_workspace_projects(
    root: Path, *, schema_directory: Path | None = None,
) -> WorkspaceDiscovery:
    descriptors = DescriptorContext(schema_directory=schema_directory or SCHEMA_DIR)
    workspace_root = root.resolve()
    root_cmake = workspace_root / "CMakeLists.txt"
    try:
        cmake_content = root_cmake.read_bytes().decode("utf-8")
    except FileNotFoundError as exc:
        raise DevToolError(f'Workspace root CMake file was not found: "{root_cmake}".') from exc
    except OSError as exc:
        raise DevToolError(f'Could not read workspace root CMake file "{root_cmake}": {exc}') from exc
    check_balanced_cmake(cmake_content, root_cmake)

    if (workspace_root / "Durin.dworkspace").is_file():
        projects = [
            WorkspaceProject(project, project.path.parent, project.path.parent.relative_to(workspace_root).as_posix())
            for project in read_workspace_manifest(workspace_root, descriptors)
        ]
    else:
        registrations = parse_cmake_values(ADD_SUBDIRECTORY_PATTERN, cmake_content)
        registrations_by_root: dict[str, list[str]] = {}
        for registration in registrations:
            registration_root = registration.split("/", 1)[0]
            registrations_by_root.setdefault(registration_root.casefold(), []).append(registration)

        descriptor_paths = sorted(
            workspace_root.glob("*/*.dproject"),
            key=lambda path: path.as_posix().casefold(),
        )
        projects: list[WorkspaceProject] = []
        seen_roots: set[str] = set()
        seen_names: dict[str, Path] = {}
        errors: list[str] = []
        for descriptor_path in descriptor_paths:
            project_root = descriptor_path.parent.resolve()
            root_key = project_root.name.casefold()
            if root_key in seen_roots:
                errors.append(f'Multiple project descriptors exist in "{project_root}".')
                continue
            seen_roots.add(root_key)
            project = read_project_descriptor(descriptors, descriptor_path)
            previous_descriptor = seen_names.get(project.name.casefold())
            if previous_descriptor is not None:
                errors.append(
                    f'Duplicate project name "{project.name}" in "{previous_descriptor}" '
                    f'and "{project.path}".'
                )
                continue
            seen_names[project.name.casefold()] = project.path
            matching = registrations_by_root.get(root_key, [])
            if len(matching) != 1:
                errors.append(
                    f'Project "{project.name}" must have exactly one root add_subdirectory registration '
                    f'for "{project_root.name}" (found {len(matching)}).'
                )
                continue
            projects.append(WorkspaceProject(project, project_root, matching[0]))

        if errors:
            raise DevToolError("Workspace project discovery failed:\n- " + "\n- ".join(sorted(errors)))

    return WorkspaceDiscovery(
        workspace_root,
        root_cmake,
        tuple(projects),
        cmake_content,
        assemble_workspace_descriptors(
            workspace_root, tuple(project.descriptor for project in projects), descriptors=descriptors,
        ),
    )


def validate_destination(
    destination: Path,
    discovery: WorkspaceDiscovery,
    *,
    label: str,
    allow_existing: bool = False,
) -> Path:
    candidate = destination if destination.is_absolute() else discovery.root / destination
    resolved = require_contained_path(candidate, discovery.root, label=label)
    errors: list[str] = []
    if resolved == discovery.root:
        errors.append(f"{label} cannot be the workspace root.")
    if resolved.exists() and not allow_existing:
        errors.append(f'{label} already exists: "{resolved}".')
    for project in discovery.projects:
        if (
            resolved == project.root
            or resolved_within(resolved, project.root)
            or resolved_within(project.root, resolved)
        ):
            errors.append(f'{label} overlaps project "{project.descriptor.name}" at "{project.root}".')
    parent = candidate.parent
    if parent.is_dir():
        folded = candidate.name.casefold()
        collisions = sorted(
            child.name
            for child in parent.iterdir()
            if child.name.casefold() == folded and child.name != candidate.name
        )
        if collisions:
            errors.append(
                f'{label} has a case-insensitive collision with "{parent / collisions[0]}".'
            )
    if errors:
        raise DevToolError("\n".join(errors))
    return resolved


def _cmake_sources(discovery: WorkspaceDiscovery) -> Iterator[str]:
    yield discovery.root_cmake_text
    for project in discovery.projects:
        for directory, children, files in os.walk(project.root):
            # Only project-root output directories are reserved. Source/Binaries can be a module.
            skipped = SKIPPED_CMAKE_DIRS
            if directory == str(project.root):
                skipped = skipped | PROJECT_OUTPUT_DIRS
            children[:] = [name for name in children if name.casefold() not in skipped]
            for filename in files:
                if os.path.normcase(filename) != CMAKE_FILENAME:
                    continue
                path = Path(directory) / filename
                try:
                    yield path.read_text(encoding="utf-8")
                except OSError as exc:
                    raise DevToolError(f'Could not read CMake file "{path}": {exc}') from exc


def require_available_cmake_target(name: str, discovery: WorkspaceDiscovery) -> None:
    folded = name.casefold()
    for content in _cmake_sources(discovery):
        for target in parse_cmake_values(CMAKE_TARGET_PATTERN, content):
            if target.casefold() == folded:
                raise DevToolError(f'CMake target "{name}" conflicts with existing target "{target}".')
