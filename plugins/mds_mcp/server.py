"""MCP server for MikuDanceStudio DirectX Extensions (see README.md).

Talks MCP over stdin / stdout and to the plug-in mds_mcp.dll over a named pipe
of this PC.  Needs nothing but Python 3.9 or later.
"""
import base64
import json
import math
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import time

PIPE_FOLDER = "\\\\.\\pipe\\"
PIPE_PREFIX = "MikuDanceStudio-MCP-"
PROGRAM = "MikuDanceStudio-DirectX-Extensions.exe"
PROTOCOLS = ("2025-06-18", "2025-03-26", "2024-11-05")
LONGEST_SIDE = 1280  # of the pictures sent to the client, unless asked otherwise


class Failure(Exception):
    """Told to the client as the result of the tool."""


class DialogOpen(Failure):
    """Not done, because a dialog is open."""


# ---- the application ------------------------------------------------------------


def running():
    """Process ids of the instances that accept commands."""
    try:
        names = os.listdir(PIPE_FOLDER)
    except OSError:
        return []
    return sorted(int(n[len(PIPE_PREFIX):]) for n in names
                  if n.startswith(PIPE_PREFIX) and n[len(PIPE_PREFIX):].isdigit())


def open_pipe(process):
    """The named pipe as a binary file; tests put another transport here."""
    deadline = time.monotonic() + 5
    while True:
        try:
            return open(f"{PIPE_FOLDER}{PIPE_PREFIX}{process}", "r+b", buffering=0)
        except PermissionError:
            raise Failure("The application runs with other rights (as administrator?) than this server.")
        except OSError as error:  # another client is connected, or it is just starting
            if time.monotonic() > deadline:
                raise Failure(f"Could not connect to the application: {error}")
            time.sleep(0.1)


class Application:
    def __init__(self):
        self.process = None  # the one to talk to
        self.pipe = None

    def disconnect(self):
        if self.pipe is not None:
            try:
                self.pipe.close()
            except OSError:
                pass
        self.pipe = None

    def connect(self):
        found = running()
        if self.process not in found:
            self.disconnect()
            self.process = None
        if self.pipe is not None:
            return
        if not found:
            raise Failure("MikuDanceStudio is not running, or it does not accept commands. Start it with app_start, "
                          "or turn on its menu: plug-in > MCP > accept commands.")
        if self.process is None:
            self.process = found[-1]
        self.pipe = open_pipe(self.process)

    def read(self, size):
        data = b""
        while len(data) < size:
            part = self.pipe.read(size - len(data))
            if not part:
                raise OSError("the pipe was closed")
            data += part
        return data

    def raw(self, *arguments):
        text = "\x1f".join("" if a is None else str(a).replace("\x1f", " ") for a in arguments)
        self.connect()
        try:
            data = text.encode("utf-8")
            message = struct.pack("<I", len(data)) + data
            while message:
                message = message[self.pipe.write(message):]
            size, = struct.unpack("<I", self.read(4))
            return json.loads(self.read(size).decode("utf-8", "replace"))
        except OSError as error:
            self.disconnect()
            raise Failure(f"The connection to the application was lost ({error}). It may have been closed or "
                          "crashed; see app_logs.")

    def call(self, *arguments):
        """A command that must be finished before going on."""
        reply = self.raw(*arguments)
        if "error" in reply:
            kind = DialogOpen if reply["error"].startswith("not done: a dialog") else Failure
            raise kind(reply["error"])
        if "waiting" in reply:
            raise DialogOpen(json.dumps(reply, ensure_ascii=False))
        return reply

    def next_frames(self, count=3, seconds=60):
        """Waits for that many passes of the main loop.  Returns open dialogs, or []."""
        first = self.call("frames")["frames"]
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            state = self.call("frames")
            if state["modal"]:
                return self.call("dialogs")["dialogs"]
            if (state["frames"] - first) % (1 << 32) >= count:
                return []
            time.sleep(0.03)
        raise Failure("The application draws no frames (is it minimised or busy?).")


app = Application()


def program_path():
    """MDS_EXE, or the EXE two folders above (plugins\\mds_mcp\\server.py)."""
    named = os.environ.get("MDS_EXE")
    path = Path(named) if named else Path(__file__).resolve().parents[2] / PROGRAM
    if not path.is_file():
        raise Failure(f"{path} does not exist. Set the environment variable MDS_EXE to the application's EXE.")
    return path


def absolute(path):
    full = os.path.abspath(os.path.expanduser(path))
    if not os.path.isfile(full):
        raise Failure(f"{full} does not exist.")
    return full


def effect_messages(dialogs):
    """Closes the error boxes of effects.  Returns their texts and other dialogs."""
    texts = []
    while dialogs:
        box = dialogs[0]
        buttons = [c for c in box["controls"] if c["class"].lower() == "button"]
        if box["title"] not in ("MikuMikuEffect", "MMEffect") or len(buttons) != 1:
            break
        texts += [c["text"] for c in box["controls"] if c["class"].lower() == "static" and c["text"]]
        app.call("press", box["window"], buttons[0]["id"])
        time.sleep(0.2)
        dialogs = app.next_frames(2)
    return texts, dialogs


def settle(applied=lambda: True, seconds=60):
    """Waits until effects that the next drawn frame loads are there.

    Loading happens while a frame is drawn, some passes of the main loop later,
    and shows a box for every error.  Same result as effect_messages.
    """
    texts, quiet = [], 0
    deadline = time.monotonic() + seconds
    while quiet < 2 and time.monotonic() < deadline:
        found, left = effect_messages(app.next_frames())
        texts += found
        if left:
            return texts, left
        try:
            quiet = quiet + 1 if applied() and not found else 0
        except DialogOpen:
            quiet = 0
        time.sleep(0.15)
    return texts, []


# ---- tools --------------------------------------------------------------------------

TOOLS = {}


def tool(description, properties=None, required=(), read_only=False):
    def register(function):
        TOOLS[function.__name__] = {
            "function": function,
            "description": description,
            "inputSchema": {"type": "object", "properties": properties or {}, "required": list(required),
                            "additionalProperties": False},
            "annotations": {"readOnlyHint": read_only, "openWorldHint": False},
        }
        return function
    return register


def text(kind="string", description="", **more):
    return {"type": kind, "description": description, **more}


SLOT = text("integer", "Slot of the model / accessory, from app_status")
OBJECT = text(description="What the slot means", enum=["model", "accessory"], default="model")
DISCARD = text("boolean", "Lose unsaved changes of the open project", default=False)
SIZE = text("integer", f"Longest side of the returned picture in pixels (default {LONGEST_SIDE})", minimum=16)
WINDOW = text("integer", "Window number from dialogs (default: the main window)")


@tool("Starts the application and waits until it accepts commands. Use it to compare the renderers, too: close it "
      "with app_close and start it again with another one.",
      {"renderer": text(description="Default: the one set in the application", enum=["dx9", "dx11", "dx12"]),
       "file": text(description="Project, model or accessory to open")})
def app_start(renderer=None, file=None):
    if running():
        raise Failure("It is already running; see app_status.")
    program = program_path()
    command = [str(program)]
    if renderer:
        command.append(f"--renderer={renderer}")
    if file:
        file = absolute(file)
    options = dict(cwd=program.parent, env={**os.environ, "MDS_MCP": "1"}, stdin=subprocess.DEVNULL,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, close_fds=True)
    detached = 0x00000008 | 0x00000200  # DETACHED_PROCESS, CREATE_NEW_PROCESS_GROUP
    try:  # leave the client's job, so that it stays open when the client ends
        started = subprocess.Popen(command, creationflags=detached | 0x01000000, **options)
    except OSError:
        started = subprocess.Popen(command, creationflags=detached, **options)
    deadline = time.monotonic() + 90
    while started.pid not in running():
        if started.poll() is not None:
            raise Failure(f"The application ended while starting (exit code {started.returncode}); see app_logs.")
        if time.monotonic() > deadline:
            raise Failure("The application runs but does not accept commands. Is plugins\\mds_mcp\\mds_mcp.dll "
                          "installed and enabled, or is a message open on the screen?")
        time.sleep(0.3)
    app.disconnect()  # from an application that was closed before
    app.process = started.pid
    # Not on the command line: the notes of a model would hold up the start.
    return open_file(file) if file else app_status()


def panel_view(view):
    """The view in the units of the camera panel, which set_view takes as well."""
    x, y, z = (round(math.degrees(angle), 4) + 0.0 for angle in view["rotation"])
    return {**view, "rotation": [-x + 0.0, y, z], "distance": -view["distance"] + 0.0}


@tool("Version, renderer, frame, view (as set_view takes it), models, accessories and their effects, and open dialogs. "
      "An effect with loaded=false is broken or was not drawn yet.", read_only=True)
def app_status():
    status = app.raw("status")
    if "waiting" not in status:
        if "view" in status:
            status["view"] = panel_view(status["view"])
        status["dialogs"] = app.call("dialogs")["dialogs"]
    status["process"] = app.process
    return status


@tool("Closes the application. With unsaved changes it asks first: see dialogs.")
def app_close():
    app.call("close")
    deadline = time.monotonic() + 15
    while app.process in running():
        if time.monotonic() > deadline:
            return {"closed": False, "dialogs": app.call("dialogs")["dialogs"]}
        try:
            open_dialogs = app.call("dialogs")["dialogs"] if app.call("frames")["modal"] else []
        except Failure:
            break
        if open_dialogs:
            return {"closed": False, "dialogs": open_dialogs}
        time.sleep(0.2)
    app.disconnect()
    return {"closed": True}


@tool("The last lines of the application's own logs (Data\\plugins.log, mikudancestudio_rhi.log, crash reports). "
      "Works without the application running.",
      {"lines": text("integer", "Lines of each log", default=40, minimum=1, maximum=400)}, read_only=True)
def app_logs(lines=40):
    folder = program_path().parent
    found = {}
    for path in [folder / "mikudancestudio_rhi.log", *sorted((folder / "Data").glob("*.log")),
                 *sorted((folder / "Data").glob("**/*_gpu.txt"))[-1:]]:
        if path.is_file():
            content = path.read_bytes()[-200000:].decode("utf-8", "replace").splitlines()
            found[str(path.relative_to(folder))] = "\n".join(content[-lines:])
    dumps = sorted((folder / "Data").glob("**/*.dmp"), key=lambda p: p.stat().st_mtime)
    return {"folder": str(folder), "logs": found,
            "newest_crash_dumps": [f"{p.relative_to(folder)}  {time.ctime(p.stat().st_mtime)}" for p in dumps[-3:]]}


@tool("Opens a file as if it was dropped on the window: project (.pmm), model (.pmx .pmd), accessory (.x .vac), "
      "motion (.vmd), pose (.vpd), sound, picture or video. Motions and poses go to the selected model. An effect "
      "with the same name is assigned automatically; effects themselves: set_effect. The notes that a model shows (terms "
      "of use) are confirmed and returned as model_information: tell the user when they matter.",
      {"path": text(), "discard_changes": DISCARD}, ["path"])
def open_file(path, discard_changes=False):
    full = absolute(path)
    if os.path.splitext(full)[1].lower() in (".fx", ".fxsub", ".emd"):
        raise Failure("Use set_effect for effects.")
    reply, information = app.raw("open", full, int(discard_changes)), []
    while "waiting" in reply:
        # A model shows its author's notes first, as a message with OK and cancel.
        box = reply["dialogs"][0] if reply["dialogs"] else None
        if box is None or not (box["title"].startswith("モデル情報") or box["title"].startswith("model infomation")):
            return reply
        information += [c["text"] for c in box["controls"] if c["class"].lower() == "static" and c["text"]]
        app.call("press", box["window"], 1)
        time.sleep(0.2)
        reply = app.raw("wait")
    if "error" in reply:
        raise Failure(reply["error"])
    messages, left = settle()
    status = app_status()
    if information:
        status["model_information"] = information
    if messages:
        status["effect_errors"] = messages
    return status


@tool("Starts an empty project.", {"discard_changes": DISCARD})
def new_project(discard_changes=False):
    app.call("new", int(discard_changes))
    app.next_frames()
    return app_status()


@tool("The tabs of MMEffect's assignment window: Main and the off-screen render targets of the effects in use (e.g. "
      "ObjectLuminousMap), each with the effect's default rules and what every model and accessory uses there. "
      "Materials are listed when they differ from their object.", read_only=True)
def effect_tabs():
    return app.call("tabs")


def find_tab(wanted):
    tabs = app.call("tabs")["tabs"]
    if isinstance(wanted, int) or str(wanted).isdigit():
        found = [t for t in tabs if t["tab"] == int(wanted)]
    else:
        found = [t for t in tabs if t["name"] == wanted] or [t for t in tabs if t["name"].lower() == wanted.lower()]
    names = ", ".join(f"{t['tab']}: {t['name']}" for t in tabs)
    if not found:
        raise Failure(f"There is no tab {wanted}. The tabs are {names}.")
    if len(found) > 1:
        raise Failure(f"Several effects have a tab {wanted}; pass its number. The tabs are {names}.")
    return found[0]["tab"]


@tool("Assigns an effect to a model or an accessory and reports whether it compiled, with the compiler's messages. "
      "`tab` chooses the tab of the assignment window; `shown` and `reset` are its check box and its reset button.",
      {"slot": SLOT, "path": text(description=".fx / .fxsub, or .emd (whole object only); empty removes the effect; "
                                              "leave it out to change only `shown` or to reset"),
       "object": OBJECT,
       "material": text("integer", "Material number from 0; -1 for the whole object", default=-1, minimum=-1),
       "tab": {"type": ["string", "integer"], "default": "Main",
               "description": "Name or number of the tab, from effect_tabs. Post-effects can only be used in Main."},
       "shown": text("boolean", "Draw the object into this tab's render target or hide it there"),
       "reset": text("boolean", "Back to the default of this tab", default=False)},
      ["slot"])
def set_effect(slot, path=None, object="model", material=-1, tab="Main", shown=None, reset=False):
    if path is None and shown is None and not reset:
        raise Failure("Pass path, shown or reset.")
    if reset and (path is not None or shown is not None):
        raise Failure("Pass reset alone.")
    kind = {"model": 0, "accessory": 1}[object]
    before = app.call("log", 0)["length"]
    full = absolute(path) if path else ""
    number = tab_number(tab)
    if number or path is None or shown is not None:
        return set_tab_effect(number, kind, slot, material, None if path is None else full, shown, reset, before)
    app.call("effect", kind, slot, material, full)

    def applied():
        now = app.call("effect_info", kind, slot, material)["path"]
        return full.lower().endswith(".emd") or os.path.normcase(now) == os.path.normcase(full)

    return effect_result(before, settle(applied, 15), kind, slot, material)


def set_tab_effect(tab, kind, slot, material, full, shown, reset, before):
    steps = [(3, "")] if reset else []
    if full is not None:
        steps.append((0, full))
    if shown is not None:
        steps.append((1 if shown else 2, ""))
    messages, failed = [], False
    for action, path in steps:
        reply = app.raw("tab", tab, kind, slot, material, action, path)
        while "waiting" in reply:  # a box for an error
            found, left = effect_messages(reply["dialogs"])
            messages += found
            if left:
                return {**reply, "messages": messages}
            reply = app.raw("wait")
        if "error" in reply:
            raise Failure(reply["error"])
        failed = "failed" in reply
        if failed:
            break
    later, left = settle()
    result = effect_result(before, (messages + later, left))
    if failed:
        result["failed"] = "the effect was not assigned"
    if left:
        return result
    name = ("model", "accessory")[kind]
    for t in app.call("tabs")["tabs"]:
        if t["tab"] == tab:
            row = next((o for o in t["objects"] if (o["object"], o["slot"]) == (name, slot)), {})
            one = next((m for m in row.get("materials", []) if m["material"] == material), row)
            result.update(tab=t["name"], **{k: one[k] for k in ("shown", "path", "loaded") if k in one})
    return result


def effect_result(before, settled, kind=None, slot=0, material=-1):
    messages, left = settled
    if left:
        return {"waiting": "a dialog is open", "dialogs": left, "messages": messages}
    log = app.call("log", before)
    result = {"log": log["text"]}
    if kind is not None:
        result.update(app.call("effect_info", kind, slot, material))
    if messages:
        result["messages"] = messages
    return result


@tool("Loads every effect again, e.g. after editing a file, and returns what the compiler says. (Changed files are "
      "also noticed by themselves when MMEffect's automatic update is on.)")
def reload_effects():
    before = app.call("log", 0)["length"]
    reply, messages = app.raw("reload"), []
    while "waiting" in reply:  # a box for every error
        found, left = effect_messages(reply["dialogs"])
        messages += found
        if left:
            return {**reply, "messages": messages}
        reply = app.raw("wait")
    if "error" in reply:
        raise Failure(reply["error"])
    later, left = settle()
    result = effect_result(before, (messages + later, left))
    if left:
        return result
    status = app.call("status")
    result["effects"] = [{"object": kind, "slot": o["slot"], **o["effect"]}
                         for kind, key in (("model", "models"), ("accessory", "accessories"))
                         for o in status[key] if o["effect"]]
    return result


@tool("MMEffect's log: compile errors and warnings of the effects.",
      {"start": text("integer", "First character (from `length` of an earlier call)", default=0, minimum=0)},
      read_only=True)
def effect_log(start=0):
    return app.call("log", start)


TAB = {"type": ["string", "integer"], "default": "Main", "description": "Name or number of the tab, from effect_tabs"}


def tab_number(tab):
    return 0 if tab in ("Main", "main", 0, "0") else find_tab(tab)


def draw_again():
    """An effect that was just assigned is loaded in one frame and drawn in the next."""
    for _ in range(2):
        app.call("redraw")
        app.next_frames(2)


def narrowed(effect, find):
    if find:
        effect["parameters"] = [p for p in effect.get("parameters", [])
                                if find.lower() in p["name"].lower() or find.lower() in p.get("semantic", "").lower()]
    return effect


@tool("What the effect of a model or accessory contains and receives: techniques (MMDPass, subsets, usable on this GPU), "
      "and every parameter with its type, semantic and value at the last draw, controller, or texture size and format. "
      "Arrays longer than 64 numbers are cut.",
      {"slot": SLOT, "object": OBJECT, "material": text("integer", "Material number; -1 for the whole object", default=-1,
                                                        minimum=-1), "tab": TAB,
       "find": text(description="Only parameters whose name or semantic contains this")}, ["slot"], read_only=True)
def effect_details(slot, object="model", material=-1, tab="Main", find=""):
    draw_again()
    return narrowed(app.call("describe", tab_number(tab), {"model": 0, "accessory": 1}[object], slot, material), find)


@tool("Compiles an effect file with the current renderer without assigning it, and returns the errors, or its techniques "
      "and parameters with the values from the file.",
      {"path": text(description=".fx / .fxsub"), "find": text(description="Only parameters that contain this")}, ["path"],
      read_only=True)
def check_effect(path, find=""):
    reply = app.call("check", absolute(path))
    return {"compiled": reply["compiled"], **narrowed(reply["effect"], find)}


@tool("Shows a texture of an effect, e.g. one of its render targets, as it is after the last frame: a picture, the range "
      "and the mean of R, G, B, A, the number of NaN / infinite values, and single pixels. Channels that the format does "
      "not have are 0.",
      {"slot": SLOT, "name": text(description="Name of the texture parameter, from effect_details"), "object": OBJECT,
       "material": text("integer", "Material number; -1 for the whole object", default=-1, minimum=-1), "tab": TAB,
       "channel": text(description="Show one channel in grey", enum=["rgb", "r", "g", "b", "a"], default="rgb"),
       "range": text("array", "Values shown as black and white (default 0, 1)", items={"type": "number"}, minItems=2,
                     maxItems=2),
       "pixels": text("array", "[x, y] of pixels whose values are wanted",
                      items={"type": "array", "items": {"type": "integer"}, "minItems": 2, "maxItems": 2}, maxItems=100),
       "level": text("integer", "Mipmap level", default=0, minimum=0),
       "face": text("integer", "Face of a cube map: +X -X +Y -Y +Z -Z", default=0, minimum=0, maximum=5),
       "max_side": SIZE}, ["slot", "name"], read_only=True)
def read_texture(slot, name, object="model", material=-1, tab="Main", channel="rgb", range=(0, 1), pixels=(), level=0,
                 face=0, max_side=LONGEST_SIDE):
    if range[0] == range[1]:
        raise Failure("The two values of range are equal.")
    draw_again()
    with tempfile.TemporaryDirectory(prefix="mds_mcp") as folder:
        target = os.path.join(folder, "texture.png")
        note = app.call("texture", tab_number(tab), {"model": 0, "accessory": 1}[object], slot, material, name, level, face,
                        target, max_side, range[0], range[1], {"rgb": -1, "r": 0, "g": 1, "b": 2, "a": 3}[channel],
                        ";".join(f"{x},{y}" for x, y in pixels))
        note.pop("ok", None)
        return [image(target), {"type": "text", "text": json.dumps(note)}]


@tool("Compares two picture files of the same size, e.g. from render_picture with save_as on two renderers or before and "
      "after a change. Returns numbers and a brightened picture of the differences.",
      {"first": text(), "second": text(),
       "threshold": text("integer", "Differences up to this (of 255) do not count", default=0, minimum=0, maximum=254),
       "max_side": SIZE}, ["first", "second"], read_only=True)
def compare_pictures(first, second, threshold=0, max_side=LONGEST_SIDE):
    with tempfile.TemporaryDirectory(prefix="mds_mcp") as folder:
        target = os.path.join(folder, "difference.png")
        result = app.call("compare", absolute(first), absolute(second), target, max_side, threshold)
        return [image(target), {"type": "text", "text": json.dumps(result)}]


def three(values):
    return [None] * 3 if values is None else values


@tool("Changes the values of an accessory as its panel does, without setting a key. Most effects are controlled by these: "
      "Si, Tr, X Y Z, Rx Ry Rz. What is left out stays as it is. Changing the frame brings back the keys.",
      {"slot": SLOT, "position": text("array", "X, Y, Z", items={"type": "number"}, minItems=3, maxItems=3),
       "rotation": text("array", "Rx, Ry, Rz in degrees", items={"type": "number"}, minItems=3, maxItems=3),
       "si": text("number", "Size"), "tr": text("number", "Opacity", minimum=0, maximum=1),
       "visible": text("boolean", "Shown"), "shadow": text("boolean", "Draws a shadow")}, ["slot"])
def set_accessory(slot, position=None, rotation=None, si=None, tr=None, visible=None, shadow=None):
    app.call("accessory", slot, *three(position), *three(rotation), si, tr, None if visible is None else int(visible),
             None if shadow is None else int(shadow))
    app.next_frames()
    return next((a for a in app.call("status")["accessories"] if a["slot"] == slot), {})


@tool("Changes the light without setting a key. What is left out stays as it is. Changing the frame brings back the keys.",
      {"color": text("array", "R, G, B from 0 to 256, as the light panel shows them (default 154)", items={"type": "number"},
                     minItems=3, maxItems=3),
       "direction": text("array", "X, Y, Z from -1 to 1 (default -0.5, -1, 0.5)", items={"type": "number"}, minItems=3,
                         maxItems=3)})
def set_light(color=None, direction=None):
    app.call("light", *three(color), *three(direction))
    app.next_frames()
    return app.call("status").get("light", {})


def image(path):
    data = Path(path).read_bytes()
    return {"type": "image", "data": base64.b64encode(data).decode("ascii"), "mimeType": "image/png"}


@tool("Renders the scene as the application writes it to an image file (without bones and other edit marks) and "
      "returns the picture. The best way to check an effect.",
      {"width": text("integer", "Output width (default: the size set in the application)", minimum=16, maximum=16384),
       "height": text("integer", "Output height", minimum=16, maximum=16384),
       "save_as": text(description="Also keep the full-size picture here (.png .bmp .jpg)"),
       "max_side": SIZE}, read_only=True)
def render_picture(width=0, height=0, save_as=None, max_side=LONGEST_SIDE):
    if bool(width) != bool(height):
        raise Failure("Give both width and height.")
    with tempfile.TemporaryDirectory(prefix="mds_mcp") as folder:
        # The application picks the format by the first extension in the whole path.
        target = os.path.abspath(save_as) if save_as else os.path.join(folder, "full.png")
        before = os.stat(target).st_mtime_ns if os.path.exists(target) else None
        app.call("picture", target, width, height)
        deadline = time.monotonic() + 180
        while app.call("saving")["saving"]:
            if time.monotonic() > deadline:
                raise Failure("The picture is not finished after 180 seconds.")
            time.sleep(0.05)
        if not os.path.exists(target) or os.stat(target).st_mtime_ns == before:
            raise Failure(f"The application could not write {target}.")
        small = os.path.join(folder, "small.png")
        size = app.call("scale", target, small, max_side)
        note = {"width": size["width"], "height": size["height"]}
        if save_as:
            note["saved"] = target
        return [image(small), {"type": "text", "text": json.dumps(note)}]


@tool("Takes a picture of a window of the application: panels, menu bar, dialogs. When parts are missing, try `screen`.",
      {"window": WINDOW, "screen": text("boolean", "Copy it from the screen; brings the window to the front for a moment",
                                        default=False), "max_side": SIZE}, read_only=True)
def capture_window(window=None, screen=False, max_side=LONGEST_SIDE):
    with tempfile.TemporaryDirectory(prefix="mds_mcp") as folder:
        target = os.path.join(folder, "window.png")
        size = app.call("capture", window, target, max_side, int(screen))
        return [image(target), {"type": "text", "text": json.dumps({"width": size["width"], "height": size["height"]})}]


@tool("Goes to a frame.", {"frame": text("integer", minimum=0)}, ["frame"])
def set_frame(frame):
    app.call("frame", frame)
    app.next_frames()
    return {"frame": frame}


@tool("Plays the motion for some seconds and returns the frame rate; `keep` leaves it playing.",
      {"seconds": text("number", default=3, minimum=0.5, maximum=60), "keep": text("boolean", default=False)})
def play(seconds=3, keep=False):
    app.call("play", 1)
    rates = []
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        time.sleep(min(0.5, max(0.0, end - time.monotonic())))
        rates.append(app.call("status"))
    playing = rates[-1]["playing"]
    if not keep:
        app.call("play", 0)
    later = [r["fps"] for r in rates[2:] if r["playing"]] or [r["fps"] for r in rates]
    return {"fps_average": round(sum(later) / len(later), 1), "fps_lowest": round(min(later), 1),
            "reached_the_end": not playing}


@tool("Moves the view without setting a key. What is left out stays as it is. Changing the frame brings back the view "
      "of the camera keys.",
      {"center": text("array", "x, y, z that the camera looks at", items={"type": "number"}, minItems=3, maxItems=3),
       "rotation": text("array", "x, y, z in degrees, as the camera panel shows them", items={"type": "number"},
                        minItems=3, maxItems=3),
       "distance": text("number", "As the camera panel shows it: larger is farther away, e.g. 45"),
       "fov": text("number", "Field of view in degrees", minimum=1, maximum=179)})
def set_view(center=None, rotation=None, distance=None, fov=None):
    angles = [None] * 3
    if rotation is not None:
        angles = [-math.radians(rotation[0]), math.radians(rotation[1]), math.radians(rotation[2])]
    app.call("view", *(center or [None] * 3), *angles, None if distance is None else -distance, fov)
    app.next_frames()
    return panel_view(app.call("status")["view"])


@tool("Names of the bones and morphs of a model, and the morph values.",
      {"slot": SLOT, "find": text(description="Only names that contain this")}, ["slot"], read_only=True)
def list_names(slot, find=""):
    names = app.call("names", slot)
    return {"bones": [b for b in names["bones"] if find in b],
            "morphs": [m for m in names["morphs"] if find in m["name"]]}


@tool("Moves and turns a bone at the current frame, without setting a key.",
      {"slot": SLOT, "bone": text(),
       "position": text("array", items={"type": "number"}, minItems=3, maxItems=3, default=[0, 0, 0]),
       "rotation": text("array", "Quaternion x, y, z, w", items={"type": "number"}, minItems=4, maxItems=4,
                        default=[0, 0, 0, 1])}, ["slot", "bone"])
def set_bone(slot, bone, position=(0, 0, 0), rotation=(0, 0, 0, 1)):
    app.call("bone", slot, bone, *position, *rotation)
    app.next_frames()
    return {"ok": True}


@tool("Sets a morph at the current frame, without setting a key.",
      {"slot": SLOT, "morph": text(), "value": text("number", minimum=0, maximum=1)}, ["slot", "morph", "value"])
def set_morph(slot, morph, value):
    app.call("morph", slot, morph, value)
    app.next_frames()
    return {"ok": True}


@tool("Lists the menu items (with check marks), or chooses one by its number. Commands that open a file dialog or a "
      "question show up in dialogs.",
      {"find": text(description="Only items whose path contains this"),
       "choose": text("integer", "Number of the item to choose")})
def menu(find="", choose=None):
    items = app.call("menu")["items"]
    if choose is None:
        return {"items": [i for i in items if find.lower() in i["path"].replace("&", "").lower()]}
    item = next((i for i in items if i["id"] == choose), None)
    if item is None:
        raise Failure(f"There is no menu item {choose}.")
    if item.get("enabled") is False:
        raise Failure(f"{item['path']} is disabled.")
    app.call("command", choose)
    time.sleep(0.3)
    open_dialogs = app.next_frames(2)
    after = next((i for i in app.call("menu")["items"] if i["id"] == choose), None)
    return {"chosen": after or item, "dialogs": open_dialogs or app.call("dialogs")["dialogs"]}


@tool("Open dialogs and messages with their texts and buttons. With `main` the controls of the main window instead.",
      {"main": text("boolean", default=False)}, read_only=True)
def dialogs(main=False):
    return app.call("controls", "") if main else app.call("dialogs")


@tool("Presses a button or ticks a box in a dialog (or the main window), or writes into a text field.",
      {"window": WINDOW, "control": text("integer", "id of the control"),
       "write": text(description="Text for a text field; leave out to press")}, ["control"])
def press(control, window=None, write=None):
    if write is not None:
        return app.call("text", window, control, write)
    app.call("press", window, control)
    time.sleep(0.5)
    if app.process not in running():
        return {"closed": True}
    return app.call("dialogs")


# ---- MCP ------------------------------------------------------------------------------

INSTRUCTIONS = (
    "Operates MikuDanceStudio DirectX Extensions on this PC to check effects and features on the real GPU. Usual "
    "steps: app_start (or app_status when it runs), open_file, set_effect, render_picture; after editing an effect "
    "file reload_effects and render_picture again. To find out why a picture is wrong: effect_details (values that "
    "the effect received), read_texture (its render targets), effect_tabs (what is drawn into which target). When a "
    "reply says that a dialog is open, read it with dialogs and answer it with press. Do not save over the user's "
    "projects or answer questions about unsaved changes without "
    "asking the user.")


def handle(message):
    method, parameters = message.get("method"), message.get("params") or {}
    if method == "initialize":
        asked = parameters.get("protocolVersion")
        return {"protocolVersion": asked if asked in PROTOCOLS else PROTOCOLS[0], "capabilities": {"tools": {}},
                "serverInfo": {"name": "mikudancestudio", "version": "1.0"}, "instructions": INSTRUCTIONS}
    if method == "ping":
        return {}
    if method == "tools/list":
        return {"tools": [{"name": name, **{k: t[k] for k in ("description", "inputSchema", "annotations")}}
                          for name, t in TOOLS.items()]}
    if method == "tools/call":
        entry = TOOLS.get(parameters.get("name"))
        if entry is None:
            raise KeyError(f"unknown tool {parameters.get('name')!r}")
        arguments = parameters.get("arguments") or {}
        schema = entry["inputSchema"]
        try:
            unknown = set(arguments) - set(schema["properties"])
            missing = [n for n in schema["required"] if n not in arguments]
            if unknown or missing:
                raise Failure(f"Unknown arguments: {sorted(unknown)}; missing: {missing}")
            result = entry["function"](**arguments)
            content = result if isinstance(result, list) else [
                {"type": "text", "text": json.dumps(result, ensure_ascii=False, indent=1)}]
            return {"content": content, "isError": False}
        except Failure as error:
            return {"content": [{"type": "text", "text": str(error)}], "isError": True}
        except Exception as error:  # the server must go on
            return {"content": [{"type": "text", "text": f"{type(error).__name__}: {error}"}], "isError": True}
    raise LookupError(f"unknown method {method!r}")


def main():
    for line in sys.stdin.buffer:
        if not line.strip():
            continue
        answer = {"jsonrpc": "2.0"}
        try:
            message = json.loads(line)
        except ValueError as error:
            answer.update(id=None, error={"code": -32700, "message": str(error)})
        else:
            if "id" not in message or "method" not in message:
                continue  # a notification or a reply
            answer["id"] = message["id"]
            try:
                answer["result"] = handle(message)
            except LookupError as error:
                code = -32602 if isinstance(error, KeyError) else -32601
                answer["error"] = {"code": code, "message": str(error.args[0])}
        sys.stdout.buffer.write(json.dumps(answer, ensure_ascii=False).encode("utf-8") + b"\n")
        sys.stdout.buffer.flush()


if __name__ == "__main__":
    main()
