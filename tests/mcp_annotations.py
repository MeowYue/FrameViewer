"""Exercise annotation writes on a background project through the real MCP client."""
import base64
import json
import math


def check_annotation_tools(client, work, inspect_png):
    foreground = client.text("list_tabs")["active_tab_id"]
    background = client.text("new_tab", activate=False)["tab_id"]
    client.text("add_media", tab_id=background, paths=[str(work / "ramp-60.y4m")])

    def capture(mode, frame=6):
        reply = client.call("capture_viewport", dict(tab_id=background, frame=frame,
                                                     grease_pencil=mode, max_width=192))
        assert not reply.get("isError"), reply
        meta, image = reply["content"]
        return json.loads(meta["text"]), base64.b64decode(image["data"])

    meta, original = capture("separate")
    w, h, _ = inspect_png(original)
    common = dict(frame=6, tab_id=background, image_width=w, image_height=h)
    literal = "抬手 ↗\n<literal> & compare 🚶"
    for text, pos in [("", (1, 1)), ("x" * 4097, (1, 1)), ("test", (w, 1))]:
        args = dict(common, x=pos[0], y=pos[1], text=text)
        assert client.call("add_text_annotation", args).get("isError")
    for xy in [[], [3], [12, 10, -1, 1], [w, 1], [True, 10]]:
        assert client.call("add_stroke_annotation", dict(common, points=xy)).get("isError")
    for bad_marker in (None, 1, "true"):
        assert client.call("add_stroke_annotation", dict(common, points=[1, 1], marker=bad_marker)).get("isError")
    assert not client.text("list_annotations", tab_id=background)["frames"]

    for bad_angle in (False, None, 361, -361, "45"):
        assert client.call("add_text_annotation", dict(common, x=10, y=10, text="bad",
                                                       rotation_degrees=bad_angle)).get("isError")
    client.text("add_text_annotation", **common, x=w / 8, y=h / 8, color="#ff01ffff", text=literal,
                font_size=8, rotation_degrees=14.5)
    meta, painted_text = capture("overlay")
    assert painted_text != original
    pencil = meta["grease_pencil"]
    assert pencil["has_text"] and pencil["has_annotations"] and not pencil["has_strokes"]
    note = pencil["layers"][0]["texts"][0]
    assert note["index"] == 0 and note["text"] == literal and note["color"] == "#ff01ffff"
    assert note["rotation_degrees"] == 14.5
    t = pencil["reference_to_image"]
    for axis, pixel in (("x", w / 8), ("y", h / 8)):
        assert math.isclose(note[axis] * t["scale_" + axis] + t["offset_" + axis], pixel)
    assert math.isclose(note["font_size"] * t["scale_y"], 8)

    client.text("add_stroke_annotation", **common, points=[w / 2 - 3, h / 2, w / 2 + 3, h / 2],
                color="#ff00ff", width=8)
    assert client.text("list_annotations", tab_id=background)["frames"] == [
        {"frame": 6, "stroke_count": 1, "text_count": 1}]
    meta, overlay = capture("overlay")
    assert inspect_png(overlay)[2][1] == (255, 0, 255)
    separate, clean = capture("separate")
    assert separate["grease_pencil"]["layers"] == meta["grease_pencil"]["layers"] and clean == original
    omit, clean = capture("omit")
    assert omit["grease_pencil"]["has_text"] and "layers" not in omit["grease_pencil"] and clean == original

    # A later highlight leaves the opaque pen visible. Repeated highlighting on
    # the right stays at 40% opacity, regardless of the supplied color alpha.
    highlight = dict(common, points=[w / 2, h / 2, 7 * w / 8, h / 2], marker=True)
    client.text("add_stroke_annotation", **highlight, color="#00ff0000")
    client.text("add_stroke_annotation", **highlight, color="#ffff0000", width=12)
    meta, highlighted = capture("overlay")
    strokes = meta["grease_pencil"]["layers"][0]["strokes"]
    assert len(strokes) == 3 and "marker" not in strokes[0]
    assert all(s["marker"] is True and s["color"] == "#66ff0000" for s in strokes[1:])
    assert strokes[1]["width"] == 24 and math.isclose(strokes[2]["width"] * t["scale_x"], 12)
    pixels = inspect_png(highlighted)[2]
    assert pixels[1] == (255, 0, 255)
    expected = [base * .6 + ink * .4 for base, ink in zip(inspect_png(overlay)[2][2], (255, 0, 0))]
    assert max(abs(actual - target) for actual, target in zip(pixels[2], expected)) < 4
    assert capture("separate")[1] == original
    assert client.text("list_tabs")["active_tab_id"] == foreground
