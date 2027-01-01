"""Adds server.py beside this file to the settings of the Claude desktop app.

    python register.py            keeps every other entry and a .bak copy
"""
import json
import os
from pathlib import Path
import shutil
import sys

NAME = "mikudancestudio"


def settings_files():
    """Both places the app uses: the ordinary one and that of the Store package."""
    roaming = Path(os.environ["APPDATA"]) / "Claude"
    packages = Path(os.environ["LOCALAPPDATA"]) / "Packages"
    folders = [roaming, *packages.glob("Claude_*/LocalCache/Roaming/Claude")]
    found = [f / "claude_desktop_config.json" for f in folders if f.is_dir()]
    existing = [p for p in found if p.is_file()]
    return existing or found[:1]


def main():
    server = Path(__file__).resolve().with_name("server.py")
    if not (server.parent / "mds_mcp.dll").is_file():
        raise SystemExit("plugins フォルダーに配置した register.py を実行してください（隣に mds_mcp.dll がありません）。")
    files = settings_files()
    if not files:
        raise SystemExit("Claude デスクトップアプリの設定フォルダーが見つかりません。")
    for path in files:
        settings = {}
        if path.is_file():
            try:
                settings = json.loads(path.read_text(encoding="utf-8-sig") or "{}")
            except ValueError as error:
                raise SystemExit(f"{path} を読めません。何も変更していません: {error}")
            shutil.copy2(path, path.with_name(path.name + ".bak"))
        settings.setdefault("mcpServers", {})[NAME] = {"command": sys.executable, "args": [str(server)]}
        path.write_text(json.dumps(settings, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        print(f"登録しました: {path}")
    print("Claude デスクトップアプリを終了し（タスクトレイのアイコンからも）、もう一度起動してください。")


if __name__ == "__main__":
    main()
