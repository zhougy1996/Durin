"""Portable paths within the deployment root, shared by DHT and DBT."""


def validate_deployment_destination(destination: str) -> None:
    if (not destination or len(destination) > 4096 or ".." in destination
            or any(c in '\\:;"<>|?*' or ord(c) < 32 for c in destination)
            or any(not part or part.endswith((" ", ".")) for part in destination.split("/"))):
        raise ValueError(f"Invalid deployment destination: {destination!r}")
