import os
import re
import subprocess
import sys

FORK_TAG_RE = re.compile(r"^v\d+\.\d+(?:[a-z]|\.\d+)?-zigai\.[1-9]\d*$")


def git(*args: str) -> str:
    return subprocess.check_output(["git", *args], text=True).strip()


def notes(tag: str, repository: str) -> str:
    if not FORK_TAG_RE.fullmatch(tag):
        raise ValueError("Expected v<upstream-version>-zigai.<n>")
    url = f"https://github.com/{repository}"
    previous = subprocess.run(
        ["git", "describe", "--tags", "--match", "v*-zigai.*", "--abbrev=0", f"{tag}^"],
        capture_output=True,
        text=True,
    )
    previous_tag = previous.stdout.strip() if previous.returncode == 0 else None
    revision = f"{previous_tag}..{tag}" if previous_tag else tag
    groups: dict[str, list[tuple[str, str]]] = {
        name: [] for name in ("Breaking Changes", "Features", "Bug Fixes", "Other Changes")
    }
    for line in git("log", "--first-parent", "--format=%H%x00%s", revision).splitlines():
        sha, subject = line.split("\0", 1)
        if re.match(r"^[a-z]+(\([^)]+\))?!:", subject):
            group = "Breaking Changes"
        elif re.match(r"^(docs|test|ci|chore|style|build)(\([^)]+\))?:", subject):
            continue
        elif re.match(r"^Merge (pull request|branch|remote-tracking branch) ", subject):
            continue
        elif re.match(r"^feat(\([^)]+\))?:", subject):
            group = "Features"
        elif re.match(r"^fix(\([^)]+\))?:", subject):
            group = "Bug Fixes"
        else:
            group = "Other Changes"
        groups[group].append((subject, sha))

    lines: list[str] = []
    for group, entries in groups.items():
        if entries:
            lines.extend([f"## {group}", ""])
            for subject, sha in entries:
                lines.append(f"- {subject} ([`{sha[:7]}`]({url}/commit/{sha}))")
            lines.append("")
    if previous_tag:
        lines.append(f"[Full changelog]({url}/compare/{previous_tag}...{tag})")
    else:
        lines.append(f"[Source]({url}/tree/{tag})")
    return "\n".join(lines) + "\n"


if __name__ == "__main__":
    print(notes(sys.argv[1], os.environ["GITHUB_REPOSITORY"]), end="")
