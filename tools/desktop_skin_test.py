#!/usr/bin/env python3
"""Tests for tools/desktop_skin.py's bindings: plain `Parameter N`, `ResetOnGestureEnd/Parameter N` (a pulse) and a
component's own `Down` handle on its Mouse Down action; the `xy` item an XYPad becomes; and the pictures a plugin's
own values draw: a FilmStrip `Image` becomes a `film` item (Revoke's lamp strips and Lever), an `Indicator` a `lamp`.

    tools/desktop_skin_test.py [<skin folder> ...]

The cases below build small TUI.json pages in the shapes Revoke's patched skin uses (Revoke docs/PARAMS.md, "The
patched skin"). Each <skin folder> given (gen_vst.py's `build/skin/<vendor> - VST - <name>`, patched if the port patches
it; Revoke's is `build/skin/310 Labs - VST - Revoke` after its build.sh) is converted too, and must leave no handle
unbound: each touch-down on a ResetOnGestureEnd handle becomes one pulse hit, each XYPad one `xy` item (no hit) with
its Down, X and Y, each FilmStrip Image one `film` item and each Indicator one `lamp`, on their handles' parameters.
In each component, a FilmStrip Image is drawn over the pictures before it and under its touch (the `hit` or `xy` comes
last). Revoke's skin (0.1.4 on) must have its 23 strips (the Lever, 17 type lamps, 5 Roll zones) and no `lamp`.
"""
import contextlib
import io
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


# Revoke's shapes (0.1.4 on): a type button (its off picture, a lamp FilmStrip over it, a pulse), a Lever (FilmStrip
# under an XYPad), a plain Button; and an Indicator lamp, Revoke's lamp until 0.1.4 and still a skin's to use.
TYPE_BTN = {"actions": [mouse_down(), {"onAction": "Enter Pressed", "handler": "Toggle Switch", "handleName": "Data"}],
            "componentsData": [sub("Focus", {}, when="WhenFocussed"),
                               sub("Image", {"imageType": "Regular", "image": "off.png"}),
                               sub("Image", {"imageType": "FilmStrip", "image": "lamp.png", "numFrames": 3,
                                             "handleName": "Lamp"})]}
INDICATOR_BTN = {"actions": [mouse_down()],
                 "componentsData": [sub("Indicator", {"onImage": "on.png", "offImage": "off.png", "indicatorId": 0,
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


def items(lines, kind):
    return [dict(f.split("=", 1) for f in l.split("\t")[1:]) for l in lines if l.startswith(kind + "\t")]


def hits(lines):
    return items(lines, "hit")


def kinds(lines):
    """The kinds of the drawn and touched items after the header (mpcskin, size, tab), in file order."""
    return [l.split("\t")[0] for l in lines[3:]]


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

    def test_lever_is_an_xy_item(self):
        remap = [("Data", "Parameter 39"), ("Down", "ResetOnGestureEnd/Parameter 39"),
                 ("X", "ResetOnGestureEnd/Parameter 40"), ("Y", "ResetOnGestureEnd/Parameter 41"),
                 ("Drawn", "Parameter 42")]
        lines, unresolved = convert(page({"L": LEVER}, [placed("L", remap, "1095 239 70 240")]))
        self.assertEqual(hits(lines), [])   # the xy item's press writes Down, X and Y together
        self.assertEqual(items(lines, "xy"), [{"x": "1095", "y": "239", "w": "70", "h": "240", "src": "puck.png",
                                               "param": "39", "px": "40", "py": "41", "reset": "dxy"}])
        kinds = [l.split("\t")[0] for l in lines if l.split("\t")[0] in ("img", "film", "xy")]
        self.assertEqual(kinds, ["film", "xy"])   # the puck over the FilmStrip, in the definition's order
        self.assertEqual(items(lines, "film"), [{"x": "1095", "y": "239", "w": "70", "h": "240", "src": "lever.png",
                                                 "param": "42", "frames": "25"}])
        self.assertEqual(unresolved, [])

    def test_type_button_lamp_strip(self):
        """A type button: its off picture, its lamp strip over it on the Lamp handle's parameter, then the pulse, which
        keeps the touch (the strip takes none)."""
        lines, unresolved = convert(page({"T": TYPE_BTN}, [placed("T", [("Data", "ResetOnGestureEnd/Parameter 35"),
                                                                         ("Lamp", "Parameter 38")])]))
        self.assertEqual(kinds(lines), ["img", "film", "hit"])
        self.assertEqual(items(lines, "img"), [{"x": "10", "y": "20", "w": "80", "h": "80", "src": "off.png"}])
        self.assertEqual(items(lines, "film"), [{"x": "10", "y": "20", "w": "80", "h": "80", "src": "lamp.png",
                                                 "param": "38", "frames": "3"}])
        self.assertEqual([(h["param"], h["mode"]) for h in hits(lines)], [("35", "pulse")])
        self.assertEqual(unresolved, [])

    def test_indicator_lamp(self):
        """An Indicator: a lamp on its handle's parameter, lit at its indicatorId of n; the pulse keeps the touch."""
        lines, unresolved = convert(page({"T": INDICATOR_BTN}, [placed("T", [("Data", "ResetOnGestureEnd/Parameter 35"),
                                                                              ("Lamp", "Parameter 38")])]))
        self.assertEqual(kinds(lines), ["lamp", "hit"])
        self.assertEqual(items(lines, "lamp"), [{"x": "10", "y": "20", "w": "80", "h": "80", "on": "on.png",
                                                 "off": "off.png", "param": "38", "id": "0", "n": "3"}])
        self.assertEqual([(h["param"], h["mode"]) for h in hits(lines)], [("35", "pulse")])
        self.assertEqual(unresolved, [])

    def test_roll_strip_zones(self):
        """Revoke's Roll strip: a picture, zone lamp strips on Zone, and the XYPad over them, in that order; one xy, no
        hit."""
        zone = lambda i: sub("Image", {"imageType": "FilmStrip", "image": "zone%d.png" % i, "numFrames": 3,
                                       "handleName": "Zone"}, "%d 0 50 80" % (50 * (i - 1)))
        roll = {"actions": [mouse_down("Down")],
                "componentsData": [sub("Image", {"imageType": "Regular", "image": "strip.png"}, "0 0 100 80"),
                                   zone(1), zone(2),
                                   sub("XYPad", {"xPositionHandle": "X", "yPositionHandle": "Y", "image": "puck.png"},
                                       "0 0 100 80")]}
        lines, unresolved = convert(page({"R": roll}, [placed("R", [
            ("Data", "Parameter 31"), ("Down", "ResetOnGestureEnd/Parameter 31"), ("X", "ResetOnGestureEnd/Parameter 32"),
            ("Y", "ResetOnGestureEnd/Parameter 33"), ("Zone", "Parameter 34")], "16 534 100 80")]))
        self.assertEqual(kinds(lines), ["img", "film", "film", "xy"])
        self.assertEqual([(z["x"], z["src"], z["param"], z["frames"]) for z in items(lines, "film")],
                         [("16", "zone1.png", "34", "3"), ("66", "zone2.png", "34", "3")])
        self.assertEqual(hits(lines), [])
        self.assertEqual(unresolved, [])

    def test_filmstrip_on_the_page(self):
        """A FilmStrip Image placed on the page itself has no handle: its first frame (param -1)."""
        tui = page({}, [])
        tui["pageData"]["componentDefinitions"]["localComponentDefinitions"][0]["value"]["componentsData"] = [
            sub("Image", {"imageType": "FilmStrip", "image": "digits.png", "numFrames": 10}, "5 5 20 30")]
        lines, unresolved = convert(tui)
        self.assertEqual(items(lines, "film"), [{"x": "5", "y": "5", "w": "20", "h": "30", "src": "digits.png",
                                                 "param": "-1", "frames": "10"}])
        self.assertEqual(unresolved, [])

    def test_xy_without_down_or_reset(self):
        """Probe 9's XY C shape (X and Y not reset), and a pad with no Mouse Down action at all."""
        pad = sub("XYPad", {"xPositionHandle": "X", "yPositionHandle": "Y", "image": "puck.png"}, "5 6 100 50")
        plain = {"actions": [mouse_down("Down")], "componentsData": [pad]}
        bare = {"actions": [], "componentsData": [pad]}
        lines, unresolved = convert(page({"C": plain, "N": bare}, [
            placed("C", [("Down", "ResetOnGestureEnd/Parameter 9"), ("X", "Parameter 10"), ("Y", "Parameter 11")]),
            placed("N", [("X", "Parameter 12"), ("Y", "Parameter 13")], "200 20 80 80")]))
        self.assertEqual([(x["x"], x["y"], x["param"], x["px"], x["py"], x["reset"]) for x in items(lines, "xy")],
                         [("15", "26", "9", "10", "11", "d"), ("205", "26", "-1", "12", "13", "")])
        self.assertEqual(hits(lines), [])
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
    """Each skin folder on the command line: every binding resolved, pulses where MPC pulses, an xy item for each XYPad
    and no hit on one."""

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
                pulses, pads, n_res, films, lamps = [], [], 0, [], []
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
                        xy = [s for s in d["componentsData"] if s["componentData"]["type"] == "XYPad"]
                        for s in d["componentsData"]:
                            sd, (sx, sy, sw, sh) = s["componentData"], desktop_skin.rect(s["bounds"])
                            dd = sd.get("data", {})
                            sp = str(params.get(dd.get("handleName", "Data"), params.get("Data", -1)))
                            sgeo = (str(int(geo["x"]) + sx), str(int(geo["y"]) + sy), str(sw), str(sh), sp)
                            if s["bounds"].get("whenVisible") == "WhenFocussed":
                                continue
                            if sd["type"] == "Image" and dd.get("imageType") == "FilmStrip" and dd.get("image"):
                                films.append(sgeo + (str(dd.get("numFrames") or 127),))
                            elif sd["type"] == "Knob" and dd.get("filmStrip"):
                                films.append(sgeo + (str(dd.get("numFrames") or 127),))
                            elif sd["type"] == "Indicator":
                                lamps.append(sgeo + (str(dd.get("indicatorId")), str(dd.get("numIndicatorsInGroup"))))
                        if xy:
                            dd = xy[0]["componentData"]["data"]
                            pads.append(dict(geo, param=str(params[down[0]]) if down else "-1",
                                             px=str(params.get(dd.get("xPositionHandle"), -1)),
                                             py=str(params.get(dd.get("yPositionHandle"), -1))))
                        elif down and down[0] in reset and not d.get("ignoreMousePresses"):
                            pulses.append(dict(geo, param=str(params[down[0]])))
                want = sorted(tuple(sorted(p.items())) for p in pulses)
                have = sorted(tuple(sorted((k, h[k]) for k in ("x", "y", "w", "h", "param"))) for h in got
                              if h["mode"] == "pulse")
                self.assertEqual(have, want)
                for p in pads:
                    self.assertFalse([h for h in got if all(h[k] == p[k] for k in "xywh")], "a hit on an XYPad")
                keys = ("x", "y", "w", "h", "param", "px", "py")
                xys = items(read(os.path.join(out, "desktop.skin")).splitlines(), "xy")
                self.assertEqual(sorted(tuple(x[k] for k in keys) for x in xys), sorted(tuple(p[k] for k in keys) for p in pads))
                lines = read(os.path.join(out, "desktop.skin")).splitlines()
                self.assertEqual(sorted(tuple(f[k] for k in ("x", "y", "w", "h", "param", "frames"))
                                        for f in items(lines, "film") if f["param"] != "-1"), sorted(films))
                self.assertEqual(sorted(tuple(l[k] for k in ("x", "y", "w", "h", "param", "id", "n"))
                                        for l in items(lines, "lamp")), sorted(lamps))
                shapes = self.strip_order(defs, t)
                if "Revoke" in os.path.basename(skin):
                    self.assertEqual(sorted(shapes.items()), sorted({
                        ("img", "film", "hit"): 17,                  # the types: off picture, lamp strip, pulse
                        ("img", "film", "film", "film", "film", "film", "xy"): 1,   # the Roll strip and its 5 zones
                        ("film", "xy"): 1}.items()))                 # the Lever
                    self.assertEqual(sum(k.count("film") * n for k, n in shapes.items()), 23)
                    self.assertEqual(lamps, [])
                    self.assertEqual(items(lines, "lamp"), [])
                print("\n%s: %d pages, %d ResetOnGestureEnd bindings, %d pulse hits, %d XYPads, %d filmstrips (knobs and "
                      "pictures; %d FilmStrip Images in %d components), %d lamps, all bound" % (
                          os.path.basename(skin), tabs, n_res, len(have), len(pads), len(films),
                          sum(k.count("film") * n for k, n in shapes.items()), sum(shapes.values()), len(lamps)),
                      file=sys.stderr)

    def strip_order(self, defs, t):
        """Each component with a FilmStrip Image, converted alone: the strips lie over the pictures drawn before them
        and its touch (hit or xy) comes after them all. Returns {its items' kinds: how many components have them}."""
        shapes = {}
        for tab in t["tabs"]:
            pg = tab["componentDefinition"] if "componentDefinition" in tab else defs[tab["componentName"]]
            for c in pg["componentsData"]:
                d = defs.get(c["componentData"]["type"])
                if d is None or not any(s["componentData"]["type"] == "Image" and
                                        s["componentData"].get("data", {}).get("imageType") == "FilmStrip"
                                        for s in d["componentsData"]):
                    continue
                with contextlib.redirect_stderr(io.StringIO()):   # its pictures aren't copied: no warnings
                    one, _ = convert(page(defs, [c]))
                body = kinds(one)
                fields = [dict(f.split("=", 1) for f in l.split("\t")[1:]) for l in one[3:]]
                who = c["componentData"].get("name") or c["componentData"]["type"]
                touch = [i for i, x in enumerate(body) if x in ("hit", "xy")]
                for i, x in enumerate(body):
                    if x != "film":
                        continue
                    self.assertTrue(all(j > i for j in touch), "%s: a strip drawn over its touch" % who)
                    f = fields[i]
                    under = [g for g, y in zip(fields[:i], body[:i]) if y == "img"]
                    inside = lambda g: (int(g["x"]) <= int(f["x"]) and int(g["y"]) <= int(f["y"]) and
                                        int(f["x"]) + int(f["w"]) <= int(g["x"]) + int(g["w"]) and
                                        int(f["y"]) + int(f["h"]) <= int(g["y"]) + int(g["h"]))
                    self.assertTrue(not under or any(inside(g) for g in under),
                                    "%s: the strip %s isn't over a picture drawn before it" % (who, f["src"]))
                shapes[tuple(body)] = shapes.get(tuple(body), 0) + 1
        return shapes


if __name__ == "__main__":
    SKINS[:] = [a for a in sys.argv[1:] if not a.startswith("-")]
    unittest.main(argv=[sys.argv[0]] + [a for a in sys.argv[1:] if a.startswith("-")])
