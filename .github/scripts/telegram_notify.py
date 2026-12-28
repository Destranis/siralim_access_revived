"""Announce a finished release on Telegram: its "What's new" notes and the installer link.

Run by .github/workflows/telegram.yml. Environment:
  TELEGRAM_BOT_TOKEN, TELEGRAM_CHAT_ID  where to send (both required unless DRY_RUN is set)
  GITHUB_EVENT_NAME, GITHUB_EVENT_PATH  the event (set by GitHub Actions; only workflow_run is announced)
  GITHUB_REPOSITORY                     owner/name
  GH_TOKEN                              optional, for reading the release text
  DRY_RUN=1                             print the message instead of sending it (for local tests)

Messages are plain text on purpose: they read cleanly with a screen reader and no event text can
break the formatting.
"""
import json
import os
import re
import sys
import urllib.parse
import urllib.request

REPO = os.environ.get("GITHUB_REPOSITORY", "Destranis/siralim_access_revived")
SITE = f"https://github.com/{REPO}"
MOD = "Siralim Access"
LIMIT = 3800  # Telegram allows 4096 characters per message


def api(path):
    req = urllib.request.Request(f"https://api.github.com/repos/{REPO}{path}",
                                 headers={"Accept": "application/vnd.github+json"})
    token = os.environ.get("GH_TOKEN")
    if token:
        req.add_header("Authorization", f"Bearer {token}")
    with urllib.request.urlopen(req, timeout=20) as r:
        return json.load(r)


def plain(markdown):
    """Markdown (release notes) to plain text with bullet points."""
    out = []
    for line in markdown.replace("\r\n", "\n").split("\n"):
        line = re.sub(r"\*\*(.+?)\*\*", r"\1", line)
        line = re.sub(r"`([^`]*)`", r"\1", line)
        line = re.sub(r"\[([^\]]+)\]\(([^)]+)\)", r"\1 (\2)", line)
        line = re.sub(r"^#+\s*", "", line)
        m = re.match(r"^(\s*)[-*]\s+(.*)$", line)
        if m:
            line = ("    " if m.group(1) else "") + "• " + m.group(2)
        out.append(line.rstrip())
    return re.sub(r"\n{3,}", "\n\n", "\n".join(out)).strip()


def shorten(text, limit):
    if len(text) <= limit:
        return text
    cut = text[:limit].rsplit("\n", 1)[0].rsplit(" ", 1)[0]
    return cut.rstrip() + " ..."


def whats_new(release_body):
    """The "What's new" section of the release notes, or the whole text if there is none."""
    body = release_body.replace("\r\n", "\n")
    m = re.search(r"^##\s*What'?s new\s*$(.*?)(?=^##\s|\Z)", body, re.M | re.S | re.I)
    text = m.group(1) if m else body
    # The notes are wrapped by hand: an indented line that is not a new bullet continues the one above.
    text = re.sub(r"\n[ \t]+(?![-*]\s)(?=\S)", " ", text)
    return plain(text)


def release_message(tag, release=None):
    if release is None:
        try:
            release = api(f"/releases/tags/{urllib.parse.quote(tag)}")
        except Exception as e:  # still announce the release, just without its text
            print(f"Could not read release {tag}: {e}", file=sys.stderr)
            release = {}
    installer = f"{SITE}/releases/download/{tag}/SiralimAccessMod-Setup.exe"
    for asset in release.get("assets", []):
        if asset.get("name", "").lower().endswith("setup.exe"):
            installer = asset["browser_download_url"]
    page = release.get("html_url") or f"{SITE}/releases/tag/{tag}"
    head = f"{MOD} {tag} is out!\n\n"
    tail = (f"\n\nDownload the installer:\n{installer}\n\n"
            "Already have the mod? Run your installer and it offers the update.\n"
            f"Full release notes: {page}")
    notes = whats_new(release.get("body") or "")
    notes = f"What's new:\n{shorten(notes, LIMIT - len(head) - len(tail) - 20)}" if notes else ""
    return head + notes + tail


def build(event_name, ev):
    if event_name != "workflow_run":
        return None
    run = ev["workflow_run"]
    tag = run.get("head_branch") or ""
    if run.get("conclusion") != "success":
        return None  # a failed or cancelled build has nothing for players to download
    return release_message(tag)


def send(text):
    token, chat = os.environ.get("TELEGRAM_BOT_TOKEN"), os.environ.get("TELEGRAM_CHAT_ID")
    if not token or not chat:
        missing = [n for n, v in (("TELEGRAM_BOT_TOKEN", token), ("TELEGRAM_CHAT_ID", chat)) if not v]
        print(f"::warning::Telegram secret(s) not set: {', '.join(missing)}. Nothing sent.")
        return
    data = urllib.parse.urlencode({"chat_id": chat, "text": text,
                                   "disable_web_page_preview": "true"}).encode()
    with urllib.request.urlopen(f"https://api.telegram.org/bot{token}/sendMessage", data, timeout=20) as r:
        if not json.load(r).get("ok"):
            sys.exit("Telegram refused the message")


def main():
    event_name = os.environ["GITHUB_EVENT_NAME"]
    with open(os.environ["GITHUB_EVENT_PATH"], encoding="utf-8") as f:
        ev = json.load(f)
    text = build(event_name, ev)
    if not text:
        print(f"Nothing to announce for {event_name}.")
        return
    if os.environ.get("DRY_RUN"):
        print(text)
        return
    send(text)


if __name__ == "__main__":
    main()
