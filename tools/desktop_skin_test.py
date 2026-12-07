#!/usr/bin/env python3
"""Tests for tools/desktop_skin.py's bindings: plain `Parameter N`, `ResetOnGestureEnd/Parameter N` (a pulse) and a
component's own `Down` handle on its Mouse Down action.

    tools/desktop_skin_test.py [<skin folder> ...]

The cases below build small TUI.json pages in the shapes Revoke's patched skin uses (Revoke docs/PARAMS.md, "The
patched skin"). Each <skin folder> given (gen_vst.py's `build/skin/<vendor> - VST - <name>`, patched if the port patches
it; Revoke's is `build/skin/310 Labs - VST - Revoke` after its build.sh) is converted too, and must leave no handle
unbound: each touch-down on a ResetOnGestureEnd handle becomes one pulse hit, and an XYPad gets no hit.
"""
import json
import os
import re
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import desktop_skin  # noqa: E402

SKINS = []


def sub(kind, data, bounds="0 0 80 80", when="Always"):
    return {"componentData": {"name": kind, "type": kind, "data": data},
            "bounds": {"bounds": bounds, "whenVisible": when, "additionalInvalidatingHandles": []}}


def mouse_down(handle="Data"):
    return {"onAction": "Mouse Down", "handler": "Toggle Switch", "handleName": handle}


def placed(kind, remap, bounds="10 20 80 80", name=""):
    return {"componentData": {"name": name, "type": kind, "data": {"handleName": "Data"}},
            "handle remapping": {"map": [{"key": k, "value": v} for k, v in remap]},
            "bounds": {"bounds": bounds, "additionalInvalidatingHandles": []}}


def page(defs, comps):
    """A one-page TUI.json (MPC OS 3.x shape) with these component definitions and placements."""
    local = [{"key": k, "value": v} for k, v in defs.items()]
    local.append({"key": "P|P", "value": {"componentsData": comps}})
    return {"pageData": {"componentDefinitions": {"localComponentDefinitions": local},
                         "tabs": [{"tabName": "P", "componentName": "P|P", "initialSize": "0 0 1280 628"}]}}


# Revoke's shapes: a type button drawn by an Indicator lamp, a Lever (FilmStrip under an XYPad), a plain Button.
TYPE_BTN = {"actions": [mouse_down(), {"onAction": "Enter Pressed", "handler": "Toggle Switch", "handleName": "Data"}],
            "componentsData": [sub("Focus", {}, when="WhenFocussed"),
                               sub("Indicator", {"onImage": "on.png", "offImage": "off.png", "indicatorId": 0,
                                                 "numIndicatorsInGroup": 3, "handleName": "Lamp"})]}
HIT_BTN = {"actions": [mouse_down()], "componentsData": [sub("Image", {"image": "kick.png"})]}
LEVER = {"actions": [mouse_down("Down")],
         "componentsData": [sub("Image", {"imageType": "FilmStrip", "image": "lever.png", "numFrames": 25,
                                          "handleName": "Drawn"}, "0 0 70 240"),
                            sub("XYPad", {"xPositionHandle": "X", "yPositionHandle": "Y", "image": "puck.png"},
                                "0 0 70 240")]}
TOGGLE = {"actions": [], "componentsData": [sub("Button", {"onImage": "a.png", "offImage": "b.png", "buttonId": 1,
                                                           "numButtonsInGroup": 1})]}


def read(path):
    with open(path) as f:
        return f.read()


def convert(tui):
    with tempfile.TemporaryDirectory() as d:
        with open(os.path.join(d, "TUI.json"), "w") as f:
            json.dump(tui, f)
        out = os.path.join(d, "out")
        _, _, _, unresolved = desktop_skin.convert(d, out)
        return read(os.path.join(out, "desktop.skin")).splitlines(), unresolved


def hits(lines):
    return [dict(f.split("=", 1) for f in l.split("\t")[1:]) for l in lines if l.startswith("hit\t")]


class Remap(unittest.TestCase):
    def test_plain_and_reset(self):
        params, reset, bad = desktop_skin.remap(placed("x", [("Data", "Parameter 12"),
                                                             ("Down", "ResetOnGestureEnd/Parameter 39"),
                                                             ("Lamp", "Parameter 38")]))
        self.assertEqual(params, {"Data": 12, "Down": 39, "Lamp": 38})
        self.assertEqual(reset, {"Down"})
        self.assertEqual(bad, [])

    def test_value_not_understood(self):
        params, reset, bad = desktop_skin.remap(placed("x", [("Data", "Parameter 3"), ("X", "Something/Parameter 4"),
                                                             ("Y", "Parameter four")]))
        self.assertEqual(params, {"Data": 3})
        self.assertEqual(bad, ["X -> Something/Parameter 4", "Y -> Parameter four"])


class Convert(unittest.TestCase):
    def test_type_button_is_a_pulse(self):
        lines, unresolved = convert(page({"T": TYPE_BTN}, [placed("T", [("Data", "ResetOnGestureEnd/Parameter 35"),
                                                                         ("Lamp", "Parameter 38")])]))
        self.assertEqual(hits(lines), [{"x": "10", "y": "20", "w": "80", "h": "80", "param": "35", "mode": "pulse",
                                        "id": "1", "n": "1"}])
        self.assertEqual(unresolved, [])

    def test_hit_button_is_a_pulse(self):
        lines, unresolved = convert(page({"K": HIT_BTN}, [placed("K", [("Data", "ResetOnGestureEnd/Parameter 27")])]))
        self.assertEqual([(h["param"], h["mode"]) for h in hits(lines)], [("27", "pulse")])
        self.assertEqual(unresolved, [])

    def test_lever_binds_down_x_y_but_gets_no_hit(self):
        remap = [("Data", "Parameter 39"), ("Down", "ResetOnGestureEnd/Parameter 39"),
                 ("X", "ResetOnGestureEnd/Parameter 40"), ("Y", "ResetOnGestureEnd/Parameter 41"),
                 ("Drawn", "Parameter 42")]
        lines, unresolved = convert(page({"L": LEVER}, [placed("L", remap, "1095 239 70 240")]))
        self.assertEqual(hits(lines), [])   # the XYPad item's press writes Down, X and Y together
        self.assertEqual(unresolved, [])

    def test_down_handle_picks_the_parameter(self):
        """A Mouse Down on a plain `Down` binds the tap to Down's parameter, not Data's."""
        d = {"actions": [mouse_down("Down")], "componentsData": [sub("Image", {"image": "a.png"})]}
        lines, unresolved = convert(page({"D": d}, [placed("D", [("Data", "Parameter 4"), ("Down", "Parameter 5")])]))
        self.assertEqual([(h["param"], h["mode"]) for h in hits(lines)], [("5", "toggle")])
        self.assertEqual(unresolved, [])

    def test_down_handle_unbound(self):
        d = {"actions": [mouse_down("Down")], "componentsData": [sub("Image", {"image": "a.png"})]}
        lines, unresolved = convert(page({"D": d}, [placed("D", [("Data", "Parameter 4")], name="Pad")]))
        self.assertEqual(unresolved, ["P/Pad: Down"])

    def test_unbound_lamp_and_axis(self):
        lines, unresolved = convert(page({"L": LEVER, "T": TYPE_BTN}, [
            placed("L", [("Data", "Parameter 39"), ("Down", "ResetOnGestureEnd/Parameter 39"),
                         ("X", "ResetOnGestureEnd/Parameter 40"), ("Drawn", "Parameter 42")], name="Lever"),
            placed("T", [("Data", "ResetOnGestureEnd/Parameter 35")], name="VINYL")]))
        self.assertEqual(unresolved, ["P/Lever: Y", "P/VINYL: Lamp"])

    def test_plain_toggle_unchanged(self):
        lines, unresolved = convert(page({"B": TOGGLE}, [placed("B", [("Data", "Parameter 7")])]))
        self.assertEqual([(h["param"], h["mode"]) for h in hits(lines)], [("7", "toggle")])
        self.assertEqual(unresolved, [])


class GivenSkins(unittest.TestCase):
    """Each skin folder on the command line: every binding resolved, pulses where MPC pulses, nothing on an XYPad."""

    def test_skins(self):
        if not SKINS:
            self.skipTest("no skin folder given")
        for skin in SKINS:
            with self.subTest(skin=os.path.basename(skin)), tempfile.TemporaryDirectory() as out:
                tabs, _, _, unresolved = desktop_skin.convert(skin, out)
                self.assertEqual(unresolved, [])
                got = hits(read(os.path.join(out, "desktop.skin")).splitlines())
                tui = os.path.join(skin, "TUI.json")
                if not os.path.exists(tui):
                    tui = os.path.join(skin, "Plugin Skins", "TUI.json")
                t = json.loads(read(tui))["pageData"]
                defs = {d["key"]: d["value"] for d in t["componentDefinitions"]["localComponentDefinitions"]}
                pulses, pads, n_res = [], [], 0
                for tab in t["tabs"]:
                    pg = tab["componentDefinition"] if "componentDefinition" in tab else defs[tab["componentName"]]
                    for c in pg["componentsData"]:
                        d = defs.get(c["componentData"]["type"])
                        if d is None:
                            continue
                        params, reset, _ = desktop_skin.remap(c)
                        n_res += len(reset)
                        geo = dict(zip("xywh", (str(v) for v in desktop_skin.rect(c["bounds"]))))
                        down = [a.get("handleName") or "Data" for a in d.get("actions", [])
                                if (a["onAction"], a["handler"]) == ("Mouse Down", "Toggle Switch")]
                        if any(s["componentData"]["type"] == "XYPad" for s in d["componentsData"]):
                            pads.append(geo)
                        elif down and down[0] in reset and not d.get("ignoreMousePresses"):
                            pulses.append(dict(geo, param=str(params[down[0]])))
                want = sorted(tuple(sorted(p.items())) for p in pulses)
                have = sorted(tuple(sorted((k, h[k]) for k in ("x", "y", "w", "h", "param"))) for h in got
                              if h["mode"] == "pulse")
                self.assertEqual(have, want)
                for p in pads:
                    self.assertFalse([h for h in got if all(h[k] == p[k] for k in "xywh")], "a hit on an XYPad")
                print("\n%s: %d pages, %d ResetOnGestureEnd bindings, %d pulse hits, %d XYPads, all bound"
                      % (os.path.basename(skin), tabs, n_res, len(have), len(pads)), file=sys.stderr)


if __name__ == "__main__":
    SKINS[:] = [a for a in sys.argv[1:] if not a.startswith("-")]
    unittest.main(argv=[sys.argv[0]] + [a for a in sys.argv[1:] if a.startswith("-")])
