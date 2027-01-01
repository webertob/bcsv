# Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
#
# This file is part of the BCSV library.
#
# Licensed under the MIT License. See LICENSE file in the project root
# for full license information.

"""Only a vX.Y.Z tag may publish: no release candidate, no branch, no pull request.

Reads .github/workflows, works out what each event would start, and evaluates the
`if` of every job that is able to publish. It fails on anything it does not
understand, so a new trigger, condition or publishing job has to be added here.
"""

import re
from pathlib import Path
from types import SimpleNamespace

import pytest

yaml = pytest.importorskip("yaml")

WORKFLOWS = Path(__file__).resolve().parents[2] / ".github" / "workflows"
HUB = "release-publish.yml"
PACKAGERS = {"build-and-publish.yml", "csharp-nuget.yml", "unity-package.yml"}

PUBLISHERS = {
    ("build-and-publish.yml", "publish-testpypi"),
    (HUB, "release"),
    (HUB, "publish-pypi"),
    (HUB, "publish-nuget-gh"),
    (HUB, "publish-nuget-org"),
    ("upm-branch.yml", "update-upm"),
}
PUBLISH_STEP = re.compile(
    r"pypi-publish|action-gh-release|gh release|nuget push|NuGet/login|twine|git push"
    r"|secrets\.(?!UNITY_)")

RELEASE_TAGS = ["v1.5.27", "v1.6.0", "v2.10.3"]
OTHER_TAGS = ["v1.6.0-rc.0", "v1.6.0-rc.12", "v1.6.0-beta.1", "v1.5.27-upm", "v1.6.0-rc.1-upm", "ci/v1.6.0"]
BRANCHES = ["master", "1.6.0-dev", "ci/1.6.0-w0", "ci/v1.6.0", "v1.6.0", "release/1.5.27"]


def load():
    return {path.name: path.read_text(encoding="utf-8") for path in WORKFLOWS.glob("*.y*ml")}


def filter_regex(pattern):
    """GitHub's filter patterns: * stops at '/', ** does not, + ? [] as in a regex."""
    parts = re.findall(r"\*\*|\*|\[[^]]*\]|[+?]|.", pattern)
    return "".join({"**": ".*", "*": "[^/]*"}.get(p, p if p[0] in "[+?" else re.escape(p)) for p in parts)


def selected(patterns, name):
    result = False
    for pattern in patterns:  # the last match decides
        if re.fullmatch(filter_regex(pattern.lstrip("!")), name):
            result = not pattern.startswith("!")
    return result


def triggers(workflow):
    on = workflow[True]  # YAML 1.1 reads the key `on` as true
    return on if isinstance(on, dict) else dict.fromkeys([on] if isinstance(on, str) else on)


def starts(workflow, event, ref_type, name):
    on = triggers(workflow)
    if event not in on:
        return False
    if event != "push":
        return True
    filters = on["push"] or {}
    assert set(filters) <= {"branches", "tags", "paths"}, f"unknown push filter: {filters}"
    if not filters.keys() & {"branches", "tags"}:
        return True
    return selected(filters.get("tags" if ref_type == "tag" else "branches", []), name)


def condition(job, event, ref_type, name):
    """Value of the job's `if`. For a workflow_run, `name` is the ref of the hub's run."""
    text = str(job.get("if", "true")).replace("${{", "").replace("}}", "")
    text = re.sub(r"!(?!=)", " not ", text.replace("&&", " and ").replace("||", " or "))
    hub_run = event == "workflow_run"
    ref = "refs/heads/master" if hub_run else f"refs/{'tags' if ref_type == 'tag' else 'heads'}/{name}"
    github = SimpleNamespace(
        event_name=event, ref=ref, ref_name="master" if hub_run else name,
        ref_type="branch" if hub_run else ref_type,
        event=SimpleNamespace(workflow_run=SimpleNamespace(
            conclusion="success" if hub_run else "", head_branch=name if hub_run else "")))
    return bool(eval(" ".join(text.split()), {"__builtins__": {}}, {  # fails on an unknown name
        "github": github, "true": True, "false": False,
        "contains": lambda text, part: part in text, "startsWith": str.startswith}))


def can_publish(workflow, job):
    permissions = job.get("permissions", workflow.get("permissions", "write-all"))
    writes = permissions == "write-all" or (
        isinstance(permissions, dict) and "write" in permissions.values())
    return writes or "environment" in job or bool(PUBLISH_STEP.search(yaml.safe_dump(job["steps"])))


def problems(texts):
    workflows = {name: yaml.safe_load(text) for name, text in texts.items()}
    found = []
    publishers = {(name, job) for name, workflow in workflows.items()
                  for job, body in workflow["jobs"].items() if can_publish(workflow, body)}
    if publishers != PUBLISHERS:
        found.append(f"publishing jobs changed: {sorted(publishers ^ PUBLISHERS)}")

    def published(event, ref_type, ref):
        return {(name, job) for name, job in publishers
                if starts(workflows[name], event, ref_type, ref)
                and condition(workflows[name]["jobs"][job], event, ref_type, ref)}

    for name in {name for name, _ in publishers}:
        unknown = set(triggers(workflows[name])) - {"push", "pull_request", "workflow_dispatch", "workflow_run"}
        if unknown:
            found.append(f"{name}: unknown trigger {unknown}")
    if triggers(workflows["upm-branch.yml"])["workflow_run"]["workflows"] != [workflows[HUB]["name"]]:
        found.append("upm-branch.yml follows something else than the hub")

    for event in ("push", "pull_request", "workflow_dispatch", "workflow_run"):
        for ref_type, refs in (("tag", OTHER_TAGS), ("branch", BRANCHES)):
            if event == "workflow_run" and ref_type == "branch":
                continue  # the push cases show that the hub never runs for a branch
            for ref in refs:
                for name, job in published(event, ref_type, ref):
                    found.append(f"{name}/{job} publishes on {event} of {ref_type} {ref}")

    # The other direction, or a guard that blocks everything would pass.
    for tag in RELEASE_TAGS:
        missing = PUBLISHERS - published("push", "tag", tag) - published("workflow_run", "tag", tag)
        if missing:
            found.append(f"{tag} does not publish {sorted(missing)}")

    started = {ref: {name for name, workflow in workflows.items() if starts(workflow, "push", kind, ref)}
               for kind, ref in (("tag", "v1.6.0-rc.1"), ("branch", "ci/x"), ("branch", "master"))}
    if started != {"v1.6.0-rc.1": PACKAGERS, "ci/x": {"ci.yml"}, "master": set()}:
        found.append(f"unexpected workflows start: {started}")
    return found


def test_only_release_tags_publish():
    assert problems(load()) == []


@pytest.mark.parametrize("name, old, new", [
    (HUB, "      - '!v*-*'", "      - '!v*-upm'"),
    (HUB, "  push:\n", "  workflow_dispatch:\n  push:\n"),
    (HUB, "  push:\n", "  push:\n    branches: ['ci/**']\n"),
    ("build-and-publish.yml", " && !contains(github.ref_name, '-')\n    environment", "\n    environment"),
    ("build-and-publish.yml", " && startsWith(github.ref, 'refs/tags/v') && !contains(github.ref_name, '-')\n    environment",
     "\n    environment"),
    ("csharp-nuget.yml", "  push:\n", "  push:\n    branches: ['ci/**']\n"),
    ("csharp-nuget.yml", "permissions:\n  contents: read", "permissions:\n  packages: write"),
    ("unity-package.yml", "permissions:\n  contents: read\n", ""),
    ("ci.yml", "python3 scripts/check_action_pins.py", "dotnet nuget push x.nupkg"),
    ("upm-branch.yml", " && github.ref_type == 'tag'", ""),
    ("upm-branch.yml", " && !contains(github.ref_name, '-')", ""),
    ("upm-branch.yml", '["Release Ship"]', '["Unity Package"]'),
])
def test_an_opened_path_is_found(name, old, new):
    texts = load()
    assert old in texts[name], "the workflow changed: adapt this case"
    texts[name] = texts[name].replace(old, new, 1)
    assert problems(texts)
