"""Autoplay NotAllowedError tap-to-resume E2E checks in headless Chrome."""

from __future__ import annotations

import copy
import time

from .cdp import CDPClient
from .web_harness import LOOPBACK_JS, LOOPBACK_OFFER_JS, assert_no_browser_errors, cdp_case


def _click_point(cdp: CDPClient, session: str, x: float, y: float) -> None:
    cdp.call("Input.dispatchMouseEvent", {"type": "mousePressed", "x": x, "y": y, "button": "left", "clickCount": 1}, session_id=session)
    cdp.call("Input.dispatchMouseEvent", {"type": "mouseReleased", "x": x, "y": y, "button": "left", "clickCount": 1}, session_id=session)


def _wait_for_snapshot(cdp: CDPClient, session: str, pred, label: str, timeout: float = 10.0) -> dict:
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline:
        last = cdp.evaluate(
            """(() => {
              const video = document.getElementById('screen');
              const overlay = document.getElementById('connection');
              const btn = document.getElementById('resumeVideo');
              const title = document.getElementById('connectionTitle');
              const sub = document.getElementById('connectionSub');
              const spinner = overlay?.querySelector('.spinner');
              const playIcon = overlay?.querySelector('.playIcon');
              if (!video || !overlay || !btn) return null;
              const rect = btn.getBoundingClientRect();
              return {
                overlayHidden: overlay.hidden,
                resumeNeeded: overlay.classList.contains('resume-needed'),
                failed: overlay.classList.contains('failed'),
                btnHidden: btn.hidden,
                btnRect: { x: rect.x, y: rect.y, w: rect.width, h: rect.height },
                title: (title?.textContent || '').trim(),
                sub: (sub?.textContent || '').trim(),
                spinnerDisplay: spinner ? getComputedStyle(spinner).display : '',
                playIconDisplay: playIcon ? getComputedStyle(playIcon).display : '',
                paused: video.paused,
                muted: video.muted,
                plays: window.__gesturePlays || [],
                readyState: video.readyState,
                videoWidth: video.videoWidth,
                blockedCount: window.__playBlockedCount || 0,
                gesturePlayCalls: window.__playGestureCalls || 0,
                sawResumePrompt: Boolean(window.__sawResumePrompt),
              };
            })()""",
            session,
        )
        if last and pred(last):
            return last
        time.sleep(0.05)
    raise RuntimeError(f"[{label}] Timed out waiting for state: {last!r}")


def _check_audio_gestures(cdp: CDPClient, session: str, label: str) -> None:
    def touch(kind, *points):
        cdp.call("Input.dispatchTouchEvent", {"type": kind, "touchPoints": points}, session_id=session)

    dock = cdp.evaluate("""(() => {
      window.__gesturePlays = [];
      window.__pauseOnUnmute = true;
      window.__releases = [];
      window.addEventListener('pointerup', e => window.__releases.push(e.isPrimary), true);
      const r = document.getElementById('mouseWheel').getBoundingClientRect();
      const x = r.x + r.width / 2, y = r.y + r.height / 2;
      if (!document.elementFromPoint(x, y)?.closest('#mouseDock')) throw Error('Mouse dock unavailable');
      return {x, y};
    })()""", session)
    for first, second, target in [(1, 2, {"x": 235, "y": 360}), (2, 1, {"x": 235, "y": 360}), (2, 1, dock)]:
        a = {"id": first, "x": 155, "y": 360}
        b = {"id": second, **target}
        touch("touchStart", a)
        touch("touchStart", a, b)
        touch("touchMove", {**a, "x": 80}, b)
        touch("touchEnd")
    releases = cdp.evaluate("window.__releases", session)
    if releases != [True, False, False, True, False, True]:
        raise RuntimeError(f"[{label}] Unexpected pinch release order: {releases}")

    touch("touchStart", {"id": 1, "x": 195, "y": 360})
    if not cdp.evaluate("!window.__gesturePlays.length && document.getElementById('screen').muted && !document.getElementById('screen').paused", session):
        raise RuntimeError(f"[{label}] Premature unmute during pinch or touch down")
    touch("touchEnd")
    recovered = _wait_for_snapshot(cdp, session, lambda s: len(s["plays"]) >= 2 and not s["paused"], label)
    if recovered["plays"] != ["unmuted", "muted"] or not recovered["muted"] or recovered["sawResumePrompt"]:
        raise RuntimeError(f"[{label}] Muted playback recovery failed: {recovered!r}")

    cdp.evaluate("window.__pauseOnUnmute = false; window.__gesturePlays = []", session)
    _click_point(cdp, session, 195, 360)
    plays = cdp.evaluate("window.__gesturePlays", session)
    if plays != ["unmuted"]:
        raise RuntimeError(f"[{label}] Unexpected mouse click play calls: {plays}")

    cdp.evaluate("window.__pauseOnUnmute = true; window.__blockMuted = true; window.__gesturePlays = []", session)
    touch("touchStart", {"id": 1, "x": 195, "y": 360})
    touch("touchEnd")
    blocked = _wait_for_snapshot(cdp, session, lambda s: s["resumeNeeded"] and not s["btnHidden"], label)
    if blocked["plays"] != ["unmuted", "muted"] or not blocked["paused"]:
        raise RuntimeError(f"[{label}] Unexpected blocked playback state: {blocked!r}")


def run_autoplay_resume_check(ws_url: str, url: str, status_state: dict) -> None:
    saved_status = copy.deepcopy(status_state)
    base_status = {
        **copy.deepcopy(saved_status),
        "platform": "darwin",
        "screenRecording": True,
        "codecs": ["H264"],
        "displays": [{
            "id": "autoplay-resume",
            "name": "Autoplay Display",
            "width": 1280,
            "height": 720,
            "pixelWidth": 1280,
            "pixelHeight": 720,
            "refreshRate": 60,
            "primary": True,
            "isPrimary": True,
            "isVirtual": False,
        }],
    }
    cases = [
        (
            "gesture_required_button_click",
            """
              document.addEventListener('DOMContentLoaded', () => {
                const v = document.getElementById('screen');
                if (v) v.autoplay = false;
              }, { capture: true });
              const origPlay = HTMLMediaElement.prototype.play;
              window.__playBlockedCount = 0;
              window.__playGestureCalls = 0;
              HTMLMediaElement.prototype.play = function () {
                if (this.id === 'screen' && !navigator.userActivation?.isActive) {
                  window.__playBlockedCount++;
                  return Promise.reject(new DOMException('play() blocked without user gesture', 'NotAllowedError'));
                }
                if (this.id === 'screen') window.__playGestureCalls++;
                return origPlay.apply(this, arguments);
              };
            """,
            "button",
        ),
        (
            "single_muted_reject_overlay_click",
            """
              localStorage.setItem('tailremote.display.autoplay-resume', JSON.stringify({ audio: false }));
              document.addEventListener('DOMContentLoaded', () => {
                const v = document.getElementById('screen');
                if (v) v.autoplay = false;
              }, { capture: true });
              const origPlay = HTMLMediaElement.prototype.play;
              let rejectedOnce = false;
              window.__playBlockedCount = 0;
              window.__playGestureCalls = 0;
              HTMLMediaElement.prototype.play = function () {
                if (this.id === 'screen' && !rejectedOnce) {
                  rejectedOnce = true;
                  window.__playBlockedCount++;
                  return Promise.reject(new DOMException('play() blocked once', 'NotAllowedError'));
                }
                if (this.id === 'screen') window.__playGestureCalls++;
                return origPlay.apply(this, arguments);
              };
            """,
            "backdrop",
        ),
        (
            "unmuted_only_block_no_prompt",
            """
              localStorage.removeItem('tailremote.display.autoplay-resume');
              document.addEventListener('DOMContentLoaded', () => {
                const overlay = document.getElementById('connection');
                const btn = document.getElementById('resumeVideo');
                const record = () => {
                  if ((overlay && overlay.classList.contains('resume-needed')) || (btn && !btn.hidden)) {
                    window.__sawResumePrompt = true;
                  }
                };
                if (overlay) new MutationObserver(record).observe(overlay, { attributes: true, subtree: true });
              }, { capture: true });
              const origPlay = HTMLMediaElement.prototype.play;
              HTMLMediaElement.prototype.play = function () {
                if (this.id === 'screen' && !this.muted) {
                  if (window.__gesturePlays) {
                    window.__gesturePlays.push('unmuted');
                    if (!window.__pauseOnUnmute) return Promise.reject(new DOMException('blocked', 'NotAllowedError'));
                    this.pause();
                    return new Promise((_, reject) => setTimeout(() =>
                      reject(new DOMException('unmute blocked', 'NotAllowedError')), 350));
                  }
                  return Promise.reject(new DOMException('unmuted autoplay blocked', 'NotAllowedError'));
                }
                if (this.id === 'screen' && window.__gesturePlays) {
                  window.__gesturePlays.push('muted');
                  if (window.__blockMuted) return Promise.reject(new DOMException('blocked', 'NotAllowedError'));
                }
                return origPlay.apply(this, arguments);
              };
            """,
            "none",
        ),
        (
            "disconnect_clears_resume_state",
            """
              localStorage.removeItem('tailremote.display.autoplay-resume');
              document.addEventListener('DOMContentLoaded', () => {
                const v = document.getElementById('screen');
                if (v) v.autoplay = false;
              }, { capture: true });
              const origPlay = HTMLMediaElement.prototype.play;
              window.__playBlockedCount = 0;
              window.__playGestureCalls = 0;
              HTMLMediaElement.prototype.play = function () {
                if (this.id === 'screen' && !navigator.userActivation?.isActive) {
                  window.__playBlockedCount++;
                  return Promise.reject(new DOMException('play() blocked without user gesture', 'NotAllowedError'));
                }
                if (this.id === 'screen') window.__playGestureCalls++;
                return origPlay.apply(this, arguments);
              };
            """,
            "disconnect",
        ),
    ]
    try:
        for label, inject_js, mode in cases:
            status_state.clear()
            status_state.update(copy.deepcopy(base_status))
            with cdp_case(ws_url, LOOPBACK_OFFER_JS + "\n" + inject_js) as (cdp, _target, session, diag):
                if mode == "none":
                    cdp.call("Emulation.setTouchEmulationEnabled", {"enabled": True, "maxTouchPoints": 5}, session_id=session)
                    cdp.call("Emulation.setDeviceMetricsOverride", {
                        "width": 390, "height": 844, "deviceScaleFactor": 2, "mobile": True,
                    }, session_id=session)
                cdp.call("Page.navigate", {"url": url + "display/autoplay-resume"}, session_id=session)

                if mode == "none":
                    playing = _wait_for_snapshot(
                        cdp,
                        session,
                        lambda s: s["overlayHidden"] and not s["paused"] and s["readyState"] >= 2 and s["videoWidth"] > 0,
                        label,
                    )
                    if playing["sawResumePrompt"] or playing["resumeNeeded"] or not playing["btnHidden"]:
                        raise RuntimeError(f"[{label}] Resume prompt unexpectedly shown on normal autoplay: {playing!r}")
                    _check_audio_gestures(cdp, session, label)
                else:
                    blocked = _wait_for_snapshot(
                        cdp,
                        session,
                        lambda s: (
                            not s["overlayHidden"]
                            and s["resumeNeeded"]
                            and not s["btnHidden"]
                            and s["paused"]
                            and s["readyState"] >= 2
                            and s["videoWidth"] > 0
                        ),
                        label,
                    )
                    if blocked["failed"] or blocked["spinnerDisplay"] != "none" or blocked["playIconDisplay"] != "block":
                        raise RuntimeError(f"[{label}] Unexpected resume overlay visual state: {blocked!r}")
                    if "NotAllowedError" in blocked["title"] or "NotAllowedError" in blocked["sub"]:
                        raise RuntimeError(f"[{label}] Technical jargon leaked into resume copy: {blocked!r}")
                    if "starting video" in blocked["sub"].lower():
                        raise RuntimeError(f"[{label}] Stuck on starting video text instead of resume prompt: {blocked!r}")
                    if blocked["btnRect"]["w"] < 40 or blocked["btnRect"]["h"] < 24:
                        raise RuntimeError(f"[{label}] Resume button has invalid bounds: {blocked['btnRect']!r}")

                    if mode == "disconnect":
                        status_state["displays"] = []
                        cdp.evaluate("window.dispatchEvent(new PopStateEvent('popstate'))", session)
                        cleared = _wait_for_snapshot(
                            cdp,
                            session,
                            lambda s: not s["overlayHidden"] and s["failed"] and not s["resumeNeeded"] and s["btnHidden"],
                            label + "_cleared",
                        )
                        _click_point(cdp, session, 40.0, 40.0)
                        time.sleep(0.15)
                        after_click = _wait_for_snapshot(cdp, session, lambda s: True, label + "_after_click", timeout=2.0)
                        if after_click["gesturePlayCalls"] != cleared["gesturePlayCalls"]:
                            raise RuntimeError(f"[{label}] Stale resume handler fired after disconnect: {after_click!r}")
                    else:
                        time.sleep(0.3)
                        still_blocked = _wait_for_snapshot(cdp, session, lambda s: True, label, timeout=2.0)
                        if still_blocked["overlayHidden"] or not still_blocked["resumeNeeded"] or still_blocked["btnHidden"]:
                            raise RuntimeError(f"[{label}] Resume prompt did not persist before user gesture: {still_blocked!r}")

                        if mode == "button":
                            cx = blocked["btnRect"]["x"] + blocked["btnRect"]["w"] / 2.0
                            cy = blocked["btnRect"]["y"] + blocked["btnRect"]["h"] / 2.0
                            _click_point(cdp, session, cx, cy)
                        else:
                            _click_point(cdp, session, 40.0, 40.0)

                        resumed = _wait_for_snapshot(
                            cdp,
                            session,
                            lambda s: (
                                s["overlayHidden"]
                                and not s["resumeNeeded"]
                                and s["btnHidden"]
                                and not s["paused"]
                                and s["readyState"] >= 2
                                and s["videoWidth"] > 0
                                and s["gesturePlayCalls"] >= 1
                            ),
                            label + "_resumed",
                        )
                        frame_ok = cdp.evaluate(
                            """new Promise((resolve) => {
                              const v = document.getElementById('screen');
                              if (!v || typeof v.requestVideoFrameCallback !== 'function') { resolve(true); return; }
                              const timer = setTimeout(() => resolve(false), 3000);
                              v.requestVideoFrameCallback(() => { clearTimeout(timer); resolve(true); });
                            })""",
                            session,
                        )
                        if not frame_ok:
                            raise RuntimeError(f"[{label}] Video did not present frames after resume click: {resumed!r}")

                assert_no_browser_errors(diag, label)

        _run_delayed_play_check(ws_url, url, status_state, base_status)
        _run_abort_error_no_prompt_check(ws_url, url, status_state, base_status)
        _run_display_switch_resume_check(ws_url, url, status_state, base_status)
        _run_status_probe_race_check(ws_url, url, status_state, base_status)
        _run_transient_disconnect_resume_check(ws_url, url, status_state, base_status)
    finally:
        status_state.clear()
        status_state.update(saved_status)


def _run_delayed_play_check(ws_url: str, url: str, status_state: dict, base_status: dict) -> None:
    label = "delayed_muted_play_no_false_prompt"
    status_state.clear()
    status_state.update(copy.deepcopy(base_status))
    init_js = LOOPBACK_OFFER_JS + """
      localStorage.removeItem('tailremote.display.autoplay-resume');
      document.addEventListener('DOMContentLoaded', () => {
        const v = document.getElementById('screen');
        if (v) v.autoplay = false;
        const overlay = document.getElementById('connection');
        const btn = document.getElementById('resumeVideo');
        const sub = document.getElementById('connectionSub');
        const record = () => {
          if ((overlay && overlay.classList.contains('resume-needed')) || (btn && !btn.hidden)) {
            window.__sawResumePrompt = true;
          }
          if (sub && !sub.hidden && /starting video/i.test(sub.textContent || '')) {
            window.__sawStartingVideo = true;
          }
        };
        if (overlay) new MutationObserver(record).observe(overlay, { attributes: true, childList: true, characterData: true, subtree: true });
      }, { capture: true });
      const origPlay = HTMLMediaElement.prototype.play;
      HTMLMediaElement.prototype.play = function () {
        if (this.id === 'screen' && !this.muted) {
          return Promise.reject(new DOMException('unmuted autoplay blocked', 'NotAllowedError'));
        }
        if (this.id === 'screen' && this.muted && !window.__delayedOnce) {
          window.__delayedOnce = true;
          const self = this;
          const args = arguments;
          return new Promise((resolve, reject) => {
            setTimeout(() => origPlay.apply(self, args).then(resolve, reject), 5300);
          });
        }
        return origPlay.apply(this, arguments);
      };
    """
    with cdp_case(ws_url, init_js) as (cdp, _target, session, diag):
        cdp.call("Page.navigate", {"url": url + "display/autoplay-resume"}, session_id=session)
        resumed = _wait_for_snapshot(
            cdp,
            session,
            lambda s: s["overlayHidden"] and not s["paused"] and s["readyState"] >= 2 and s["videoWidth"] > 0,
            label,
            timeout=12.0,
        )
        saw_starting = cdp.evaluate("Boolean(window.__sawStartingVideo)", session)
        if not saw_starting:
            raise RuntimeError(f"[{label}] Slow-connect check did not run during delayed play: {resumed!r}")
        if resumed["sawResumePrompt"] or resumed["resumeNeeded"] or not resumed["btnHidden"]:
            raise RuntimeError(f"[{label}] False resume prompt shown while muted play() was still pending: {resumed!r}")
        assert_no_browser_errors(diag, label)


def _run_abort_error_no_prompt_check(ws_url: str, url: str, status_state: dict, base_status: dict) -> None:
    label = "abort_error_retries_without_resume_prompt"
    status_state.clear()
    status_state.update(copy.deepcopy(base_status))
    init_js = LOOPBACK_OFFER_JS + """
      localStorage.setItem('tailremote.display.autoplay-resume', JSON.stringify({ audio: false }));
      document.addEventListener('DOMContentLoaded', () => {
        const v = document.getElementById('screen');
        if (v) v.autoplay = false;
        const overlay = document.getElementById('connection');
        const btn = document.getElementById('resumeVideo');
        const record = () => {
          if ((overlay && overlay.classList.contains('resume-needed')) || (btn && !btn.hidden)) {
            window.__sawResumePrompt = true;
          }
        };
        if (overlay) new MutationObserver(record).observe(overlay, { attributes: true, subtree: true });
      }, { capture: true });
      const origPlay = HTMLMediaElement.prototype.play;
      let abortCount = 0;
      HTMLMediaElement.prototype.play = function () {
        if (this.id === 'screen' && abortCount < 3) {
          abortCount++;
          return Promise.reject(new DOMException('play() interrupted by new load', 'AbortError'));
        }
        return origPlay.apply(this, arguments);
      };
    """
    with cdp_case(ws_url, init_js) as (cdp, _target, session, diag):
        cdp.call("Page.navigate", {"url": url + "display/autoplay-resume"}, session_id=session)
        resumed = _wait_for_snapshot(
            cdp,
            session,
            lambda s: s["overlayHidden"] and not s["paused"] and s["readyState"] >= 2 and s["videoWidth"] > 0,
            label,
            timeout=10.0,
        )
        if resumed["sawResumePrompt"] or resumed["resumeNeeded"] or not resumed["btnHidden"]:
            raise RuntimeError(f"[{label}] Resume prompt unexpectedly shown on AbortError: {resumed!r}")
        assert_no_browser_errors(diag, label)


def _run_display_switch_resume_check(ws_url: str, url: str, status_state: dict, base_status: dict) -> None:
    label = "display_switch_resets_resume_prompt"
    two_displays = copy.deepcopy(base_status)
    two_displays["displays"].append({
        **copy.deepcopy(base_status["displays"][0]),
        "id": "autoplay-resume-2",
        "name": "Second Display",
        "primary": False,
        "isPrimary": False,
    })
    status_state.clear()
    status_state.update(two_displays)
    init_js = LOOPBACK_OFFER_JS + """
      localStorage.removeItem('tailremote.display.autoplay-resume');
      localStorage.removeItem('tailremote.display.autoplay-resume-2');
      window.__offerCalls = 0;
      window.__displaySwitchCalls = 0;
      const prevFetch = window.fetch;
      window.fetch = async (path, options) => {
        if (path === '/api/offer') window.__offerCalls++;
        if (path === '/api/sessions/autoplay-loopback/display') {
          window.__displaySwitchCalls++;
          return Response.json({ ok: true });
        }
        return prevFetch(path, options);
      };
      document.addEventListener('DOMContentLoaded', () => {
        const v = document.getElementById('screen');
        if (v) v.autoplay = false;
      }, { capture: true });
      const origPlay = HTMLMediaElement.prototype.play;
      HTMLMediaElement.prototype.play = function () {
        if (this.id === 'screen' && window.__displaySwitchCalls === 0) {
          return Promise.reject(new DOMException('play() blocked on display 1', 'NotAllowedError'));
        }
        return origPlay.apply(this, arguments);
      };
    """
    with cdp_case(ws_url, init_js) as (cdp, _target, session, diag):
        cdp.call("Page.navigate", {"url": url + "display/autoplay-resume"}, session_id=session)
        _wait_for_snapshot(
            cdp,
            session,
            lambda s: (
                not s["overlayHidden"]
                and s["resumeNeeded"]
                and not s["btnHidden"]
                and s["paused"]
                and s["readyState"] >= 2
                and s["videoWidth"] > 0
            ),
            label + "_blocked",
        )
        deadline = time.monotonic() + 5.0
        while time.monotonic() < deadline:
            if cdp.evaluate("window.__loopbackHostPc?.connectionState === 'connected'", session):
                break
            time.sleep(0.05)
        time.sleep(0.1)
        cdp.evaluate(
            """(() => {
              const btn = document.querySelector('.disp-item[data-display-id="autoplay-resume-2"]');
              if (!btn) throw new Error('second display switcher button missing');
              btn.click();
            })()""",
            session,
        )
        switched = _wait_for_snapshot(
            cdp,
            session,
            lambda s: s["overlayHidden"] and not s["resumeNeeded"] and s["btnHidden"] and not s["paused"] and s["readyState"] >= 2,
            label + "_switched",
        )
        counts = cdp.evaluate("({ offers: window.__offerCalls, switches: window.__displaySwitchCalls, path: location.pathname })", session)
        if counts != {"offers": 1, "switches": 1, "path": "/display/autoplay-resume-2"}:
            raise RuntimeError(f"[{label}] Expected live display switch on existing session: {counts!r}, {switched!r}")
        assert_no_browser_errors(diag, label)


def _run_status_probe_race_check(ws_url: str, url: str, status_state: dict, base_status: dict) -> None:
    label = "pending_status_probe_does_not_overwrite_resume"
    status_state.clear()
    status_state.update(copy.deepcopy(base_status))
    init_js = LOOPBACK_JS + """
      localStorage.removeItem('tailremote.display.autoplay-resume');
      const fetchApi = window.fetch;
      let statusCalls = 0;
      window.__probeDone = false;
      window.__playGestureCalls = 0;
      window.fetch = async (path, options) => {
        if (path === '/api/status') {
          statusCalls++;
          if (statusCalls >= 2 && !window.__probeTriggered) {
            window.__probeTriggered = true;
            const res = await fetchApi(path, options);
            window.__triggerBlockedNow?.();
            await new Promise((r) => setTimeout(r, 250));
            window.__probeDone = true;
            return res;
          }
          return fetchApi(path, options);
        }
        if (path === '/api/offer') return window.__answerLoopback(options, 'autoplay-probe-race', {paused: true});
        return fetchApi(path, options);
      };
      document.addEventListener('DOMContentLoaded', () => {
        const v = document.getElementById('screen');
        if (v) v.autoplay = false;
      }, { capture: true });
      const origPlay = HTMLMediaElement.prototype.play;
      HTMLMediaElement.prototype.play = function () {
        if (this.id === 'screen' && !this.muted && !navigator.userActivation?.isActive) {
          return Promise.reject(new DOMException('unmuted blocked', 'NotAllowedError'));
        }
        if (this.id === 'screen' && this.muted && !navigator.userActivation?.isActive && !window.__probeBlockedFired) {
          return new Promise((resolve, reject) => {
            window.__triggerBlockedNow = () => {
              window.__probeBlockedFired = true;
              window.__restoreTrack?.();
              reject(new DOMException('muted blocked during probe', 'NotAllowedError'));
            };
          });
        }
        if (this.id === 'screen' && navigator.userActivation?.isActive) {
          window.__playGestureCalls++;
          return origPlay.apply(this, arguments);
        }
        return Promise.reject(new DOMException('still blocked', 'NotAllowedError'));
      };
    """
    with cdp_case(ws_url, init_js) as (cdp, _target, session, diag):
        cdp.call("Page.navigate", {"url": url + "display/autoplay-resume"}, session_id=session)
        deadline = time.monotonic() + 10.0
        while time.monotonic() < deadline:
            if cdp.evaluate("Boolean(window.__probeDone)", session):
                break
            time.sleep(0.05)
        else:
            raise RuntimeError(f"[{label}] Timed out waiting for slow-connect status probe")

        time.sleep(0.2)
        state = cdp.evaluate(
            """(() => {
              const overlay = document.getElementById('connection');
              const sub = document.getElementById('connectionSub');
              const btn = document.getElementById('resumeVideo');
              const ds = document.getElementById('dataSaverButton');
              const rect = btn.getBoundingClientRect();
              return {
                overlayHidden: overlay.hidden,
                resumeNeeded: overlay.classList.contains('resume-needed'),
                btnHidden: btn.hidden,
                dsHidden: ds.hidden,
                sub: (sub.textContent || '').trim(),
                btnRect: { x: rect.x, y: rect.y, w: rect.width, h: rect.height },
              };
            })()""",
            session,
        )
        if (
            state["overlayHidden"]
            or not state["resumeNeeded"]
            or state["btnHidden"]
            or not state["dsHidden"]
            or "resume" not in state["sub"].lower()
        ):
            raise RuntimeError(f"[{label}] Status probe overwrote resume prompt: {state!r}")

        cx = state["btnRect"]["x"] + state["btnRect"]["w"] / 2.0
        cy = state["btnRect"]["y"] + state["btnRect"]["h"] / 2.0
        _click_point(cdp, session, cx, cy)
        _wait_for_snapshot(
            cdp,
            session,
            lambda s: s["overlayHidden"] and not s["resumeNeeded"] and s["btnHidden"] and not s["paused"] and s["readyState"] >= 2,
            label + "_resumed",
        )
        assert_no_browser_errors(diag, label)


def _run_transient_disconnect_resume_check(ws_url: str, url: str, status_state: dict, base_status: dict) -> None:
    label = "transient_disconnect_restores_resume_prompt"
    status_state.clear()
    status_state.update(copy.deepcopy(base_status))
    init_js = LOOPBACK_OFFER_JS + """
      localStorage.removeItem('tailremote.display.autoplay-resume');
      window.__offerCalls = 0;
      window.__playGestureCalls = 0;
      const prevFetch = window.fetch;
      window.fetch = async (path, options) => {
        if (path === '/api/offer') window.__offerCalls++;
        return prevFetch(path, options);
      };
      const OrigPC = window.RTCPeerConnection;
      window.RTCPeerConnection = function (...args) {
        const pc = new OrigPC(...args);
        if (!window.__viewerPc) window.__viewerPc = pc;
        return pc;
      };
      window.RTCPeerConnection.prototype = OrigPC.prototype;
      document.addEventListener('DOMContentLoaded', () => {
        const v = document.getElementById('screen');
        if (v) v.autoplay = false;
      }, { capture: true });
      const origPlay = HTMLMediaElement.prototype.play;
      HTMLMediaElement.prototype.play = function () {
        if (this.id === 'screen' && !navigator.userActivation?.isActive) {
          return Promise.reject(new DOMException('play() blocked without user gesture', 'NotAllowedError'));
        }
        if (this.id === 'screen') window.__playGestureCalls++;
        return origPlay.apply(this, arguments);
      };
    """
    with cdp_case(ws_url, init_js) as (cdp, _target, session, diag):
        cdp.call("Page.navigate", {"url": url + "display/autoplay-resume"}, session_id=session)
        _wait_for_snapshot(
            cdp,
            session,
            lambda s: not s["overlayHidden"] and s["resumeNeeded"] and not s["btnHidden"] and s["paused"] and s["readyState"] >= 2,
            label + "_blocked",
        )
        cdp.evaluate(
            """(() => {
              const pc = window.__viewerPc;
              window.__forcedConnState = 'disconnected';
              Object.defineProperty(pc, 'connectionState', {
                configurable: true,
                get: () => window.__forcedConnState,
              });
              pc.onconnectionstatechange?.();
            })()""",
            session,
        )
        _wait_for_snapshot(
            cdp,
            session,
            lambda s: not s["overlayHidden"] and not s["resumeNeeded"] and s["btnHidden"],
            label + "_reconnecting",
            timeout=5.0,
        )
        cdp.evaluate(
            """(() => {
              const pc = window.__viewerPc;
              window.__forcedConnState = 'connected';
              pc.onconnectionstatechange?.();
            })()""",
            session,
        )
        restored = _wait_for_snapshot(
            cdp,
            session,
            lambda s: not s["overlayHidden"] and s["resumeNeeded"] and not s["btnHidden"] and s["paused"],
            label + "_restored",
            timeout=5.0,
        )
        time.sleep(0.35)
        if cdp.evaluate("window.__offerCalls", session) != 1:
            raise RuntimeError(f"[{label}] Expected same session recovery without extra /api/offer")
        cx = restored["btnRect"]["x"] + restored["btnRect"]["w"] / 2.0
        cy = restored["btnRect"]["y"] + restored["btnRect"]["h"] / 2.0
        _click_point(cdp, session, cx, cy)
        _wait_for_snapshot(
            cdp,
            session,
            lambda s: s["overlayHidden"] and not s["resumeNeeded"] and s["btnHidden"] and not s["paused"] and s["readyState"] >= 2,
            label + "_resumed",
        )
        assert_no_browser_errors(diag, label)
