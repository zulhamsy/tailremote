"""Touch gestures on the viewer input channel."""

import time


def run_touch_click_checks(cdp, sid, touch, mode):
    def point(x, y=400, finger=1):
        return {"x": x, "y": y, "id": finger}

    def check(name, expected, *, drag=False, wheel=False):
        events = cdp.evaluate("window.__directInputEvents.splice(0)", sid)
        buttons = [(e["op"], e["button"]) for e in events if e["op"] in (2, 3)]
        ops = [e["op"] for e in events]
        if buttons != expected or (4 in ops) != wheel:
            raise RuntimeError(f"{mode} {name}: {events}")
        if drag and 1 not in ops[ops.index(2) + 1:ops.index(3)]:
            raise RuntimeError(f"{mode} drag missing move: {events}")

    left = [(2, 0), (3, 0)]
    right = [(2, 2), (3, 2)]
    start = [point(170)]
    pair = [point(178), point(230, finger=2)]
    cdp.evaluate("window.__directInputEvents = []", sid)
    for count in (1, 2):
        for _ in range(count):
            touch("touchStart", start)
            touch("touchEnd", [])
        time.sleep(.22)
        check(f"{count} taps", left * count)

    if mode == "direct":
        touch("touchStart", start)
        touch("touchEnd", [])
        time.sleep(.05)
        touch("touchStart", start)
        touch("touchMove", [point(170, 406)])
        time.sleep(.46)
        check("second touch held after 6 px motion", [])
        touch("touchEnd", [])
        check("second touch released below zoom threshold", left * 2)

    for action in ("lift", "drag", "cancel", "cancel drag", "second finger", "blur"):
        touch("touchStart", start)
        time.sleep(.55)
        check(f"before {action}", [])
        if "drag" in action:
            for x in (190, 210, 230):
                touch("touchMove", [point(x)])
                time.sleep(.02)
        elif action == "second finger":
            touch("touchStart", [*start, pair[1]])
        elif action == "blur":
            cdp.evaluate("window.dispatchEvent(new Event('blur'))", sid)
        touch("touchCancel" if "cancel" in action else "touchEnd", [])
        drag = "drag" in action
        check(action, left if drag else right if action == "lift" else [], drag=drag)

    touch("touchStart", start)
    touch("touchMove", [point(173)])
    time.sleep(.55)
    touch("touchMove", [point(167)])
    check("hold with jitter", [])
    touch("touchEnd", [])
    check("release with jitter", right)

    touch("touchStart", start)
    touch("touchMove", [point(255)])
    touch("touchStart", [point(255), point(310, finger=2)])
    touch("touchEnd", [])
    check("second finger after swipe", [])

    touch("touchStart", pair)
    time.sleep(1)
    touch("touchEnd", [])
    check("two fingers resting", [])

    cdp.evaluate("""(() => {
      window.touchCounts = [];
      const record = e => {
        window.touchCounts.push(e.targetTouches.length);
        if (!e.targetTouches.length) {
          window.removeEventListener('touchstart', record, true);
          window.removeEventListener('touchend', record, true);
        }
      };
      window.addEventListener('touchstart', record, true);
      window.addEventListener('touchend', record, true);
    })()""", sid)
    touch("touchStart", start)
    time.sleep(.1)
    touch("touchMove", [point(178)])
    touch("touchStart", pair)
    touch("touchMove", [point(174), point(235, finger=2)])
    touch("touchEnd", [point(174)])
    check("first lift", [])
    touch("touchMove", [point(250, finger=2)])
    time.sleep(.08)
    if cdp.evaluate("window.__directInputEvents.length", sid):
        raise RuntimeError(f"{mode} remaining finger sent input")
    touch("touchEnd", [])
    counts = cdp.evaluate("window.touchCounts", sid)
    if counts != [1, 2, 1, 0]:
        raise RuntimeError(f"{mode} staggered tap touch counts: {counts}")
    check("staggered tap", right)

    touch("touchStart", pair)
    touch("touchCancel", [])
    check("cancel pair", [])

    touch("touchStart", pair)
    for y in (410, 420, 430):
        touch("touchMove", [point(178, y), point(230, y, 2)])
    time.sleep(.1)
    touch("touchEnd", [point(178, 430)])
    touch("touchStart", [point(178, 430), point(230, 430, 2)])
    touch("touchEnd", [])
    check("scroll", [], wheel=True)
