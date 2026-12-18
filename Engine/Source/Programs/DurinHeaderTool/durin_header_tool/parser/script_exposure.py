"""Language-neutral positive script exposure; no Python runtime dependency."""
import re


def script_exposure(fields, allowed, location):
    result = {}
    for key, value in fields:
        if not key.startswith("Script"):
            continue
        if key not in allowed or key in result:
            raise ValueError(f"{location}: unsupported or duplicate script specifier {key}")
        if key == "ScriptName":
            match = re.fullmatch(r'"([A-Za-z_][A-Za-z_0-9]*)"', value or "")
            if not match:
                raise ValueError(f"{location}: ScriptName requires a quoted identifier")
            result[key] = match.group(1)
        else:
            if value is not None:
                raise ValueError(f"{location}: {key} is a flag")
            result[key] = True
    if result.get("ScriptReadOnly") and result.get("ScriptReadWrite"):
        raise ValueError(f"{location}: ScriptReadOnly and ScriptReadWrite conflict")
    return result
