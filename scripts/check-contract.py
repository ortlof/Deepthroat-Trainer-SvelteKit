#!/usr/bin/env python3
"""Check that schema/trainer.json matches the firmware's JSON maps.

The schema is the shared contract. This reads the `read()` and `update()` blocks
of TrainerStateService.h and TrainerSettingsService.h, expands the dynamic level
and preset families from the firmware's own constants, and fails if either side
has a key the other does not.

    python3 scripts/check-contract.py
"""

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
STATE = ROOT / "src/TrainerStateService.h"
SETTINGS = ROOT / "src/TrainerSettingsService.h"
MATH = ROOT / "src/trainer_math.h"


def block(path: Path, start_marker: str, end_marker: str, what: str) -> str:
    text = path.read_text()
    start = text.find(start_marker)
    if start < 0:
        raise SystemExit(f"FAIL {path.name}: no {what} block")
    end = text.find(end_marker, start)
    if end < 0:
        raise SystemExit(f"FAIL {path.name}: no end of {what} block")
    return text[start:end]


def keys_in(text: str) -> set[str]:
    return set(re.findall(r'root\["([a-z0-9_]+)"\]', text))


def integer_constant(path: Path, name: str) -> int:
    match = re.search(rf"\b{name}\s*=\s*(\d+)\s*;", path.read_text())
    if not match:
        raise SystemExit(f"FAIL {path.name}: no {name}")
    return int(match.group(1))


def dynamic_settings_keys() -> set[str]:
    levels = integer_constant(MATH, "kMaxLevels")
    presets = integer_constant(SETTINGS, "kLadderPresets")
    keys = set()
    for i in range(1, levels + 1):
        keys.add(f"level{i}_mm")
        keys.add(f"level{i}_max_mm")
    for i in range(1, presets + 1):
        keys.add(f"ladder_preset{i}_name")
        keys.add(f"ladder_preset{i}_base")
        keys.add(f"ladder_preset{i}_width")
        keys.add(f"ladder_preset{i}_levels")
    return keys


def compare(name: str, schema_keys: set[str], firmware_keys: set[str], problems: list[str]) -> None:
    missing_in_schema = sorted(firmware_keys - schema_keys)
    missing_in_firmware = sorted(schema_keys - firmware_keys)
    if missing_in_schema:
        problems.append(f"{name}: firmware has keys the schema lacks: {missing_in_schema}")
    if missing_in_firmware:
        problems.append(f"{name}: schema has keys the firmware lacks: {missing_in_firmware}")


def main() -> int:
    schema = json.loads((ROOT / "schema/trainer.json").read_text())
    problems: list[str] = []

    state_read = keys_in(
        block(STATE, "static void read(TrainerState", "static StateUpdateResult update", "read")
    )
    state_update = keys_in(
        block(STATE, "static StateUpdateResult update(JsonObject", "\n};", "update")
    )
    settings_read = keys_in(
        block(SETTINGS, "static void read(TrainerSettings", "static StateUpdateResult update", "read")
    )

    compare("state read", set(schema["state"]), state_read, problems)
    compare("state commands", set(schema["commands"]), state_update, problems)
    compare(
        "settings",
        set(schema["settings"]),
        settings_read | dynamic_settings_keys(),
        problems,
    )

    if problems:
        for problem in problems:
            print("FAIL", problem)
        return 1

    print(
        f"contract: {len(schema['state'])} state keys, "
        f"{len(schema['commands'])} commands, {len(schema['settings'])} settings keys, "
        "both sides agree"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
