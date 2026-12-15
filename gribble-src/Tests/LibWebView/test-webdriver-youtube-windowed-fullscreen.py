#!/usr/bin/env python3
# Copyright (c) 2026-present, the Ladybird developers.
# SPDX-License-Identifier: BSD-2-Clause

"""Exercise the shipped YouTube windowed-layout userscript on a local DOM fixture.

Only this test's in-memory source copy changes the HTTPS YouTube @match entries
and the script's exact host predicate to the owned loopback fixture. The shipped
userscript is never changed to permit a test origin.
"""

import argparse
import http.server
import runpy
import subprocess
import tempfile
import threading
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


class FixtureHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path.split("?", 1)[0] not in {"/watch", "/next"}:
            self.send_error(404)
            return
        body = b"""<!doctype html><meta charset=utf-8><title>Windowed player fixture</title>
<style>
* { box-sizing:border-box; }
html, body { margin:0; min-height:100%; }
#masthead-container { position:fixed; inset:0 0 auto; height:56px; background:#222; color:white; z-index:10; }
ytd-page-manager { display:block; margin-top:56px; }
#full-bleed-container { display:none; position:relative; width:100%; }
ytd-watch-flexy[theater] #full-bleed-container { display:flex; }
#player-full-bleed-container,#player-container,ytd-player,#container,#movie_player,.html5-video-container { position:relative; width:100%; }
#movie_player { background:#000; }
.html5-video-container { height:100%; }
video { display:block; width:100%; height:100%; background:#050505; }
#primary { display:flex; }
#player { width:70%; height:300px; background:#111; }
#below { min-height:1000px; padding:18px; }
#comments { margin-top:30px; height:400px; }
.ytp-right-controls { position:absolute; right:0; bottom:0; display:flex; z-index:2; }
.ytp-right-controls-right { display:flex; }
.ytp-button { width:44px; height:36px; border:0; color:white; background:#333; display:inline-flex; align-items:center; justify-content:center; overflow:hidden; }
.ytp-size-button::before { content:""; width:16px; height:11px; border:1px solid currentColor; }
.ytp-fullscreen-button::before { content:""; width:12px; height:12px; border:1px solid currentColor; }
</style>
<div id=ytd-app><div id=masthead-container>Site masthead</div><ytd-page-manager><ytd-watch-flexy>
<div id=full-bleed-container><div id=player-full-bleed-container><div id=player-container></div></div></div>
<div id=primary><div id=player><ytd-player id=ytd-player><div id=container><div id=movie_player>
<div class=html5-video-container><video id=fixture-video muted playsinline style="position:absolute;left:50%;top:0;transform:translateX(-50%)"></video></div>
<div class=ytp-right-controls><div class=ytp-right-controls-left></div><div class=ytp-right-controls-right><button class="ytp-button ytp-size-button" aria-label="Theater mode"></button><button class="ytp-button ytp-fullscreen-button" aria-label="Fullscreen"></button></div></div>
</div></div></ytd-player></div><section id=below><h1>Video title</h1><p>Scroll target</p><div id=comments>Comments</div></section></div>
</ytd-watch-flexy></ytd-page-manager></div>
<script>
window.open = (...args) => { window.__opened = (window.__opened || 0) + 1; return null; };
const flexy = document.querySelector('ytd-watch-flexy');
const fullBleedHost = document.querySelector('#player-container');
const normalHost = document.querySelector('#player');
const ytdPlayer = document.querySelector('ytd-player');
function toggleTheater() {
  if (flexy.hasAttribute('theater')) normalHost.append(ytdPlayer);
  else fullBleedHost.append(ytdPlayer);
  flexy.toggleAttribute('theater');
}
document.querySelector('.ytp-size-button').addEventListener('click', toggleTheater);
window.__fixtureVideo = document.querySelector('video');
window.__fixtureVideo.volume = 0.37;
window.__fixtureVideo.muted = true;
</script>"""
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_args):
        pass


def command(port, session, method, path, body=None):
    status, payload, raw = helpers["request"](port, method, f"/session/{session}/{path}", body)
    assert status == 200, f"WebDriver {method} {path} failed with HTTP {status}: {raw}"
    return payload["value"]


def install_fixture_script(port, session, source, name):
    result = command(port, session, "POST", "execute/async", {
        "script": """
          const [source, name] = arguments;
          const done = arguments[arguments.length - 1];
          const waitFor = (predicate, label) => new Promise((resolve, reject) => {
            const deadline = Date.now() + 15000;
            const poll = () => {
              if (predicate()) return resolve();
              if (Date.now() >= deadline) return reject(new Error(`Timed out waiting for ${label}`));
              setTimeout(poll, 25);
            };
            poll();
          });
          (async () => {
            try {
              const tab = document.querySelector("#tab-script");
              tab.click();
              await waitFor(() => tab.getAttribute("aria-selected") === "true", "script tab");
              document.querySelector("#new-script").click();
              await waitFor(() => {
                const workspace = document.querySelector("#editor-workspace");
                const indicator = document.querySelector("#draft-indicator");
                const editor = document.querySelector("#source-editor");
                return workspace && !workspace.hidden && indicator?.textContent === "New draft"
                  && editor?.value.includes("// @name        New userscript");
              }, "new script draft readiness");
              const editor = document.querySelector("#source-editor");
              editor.value = source;
              editor.dispatchEvent(new Event("input", {bubbles: true}));
              document.querySelector("#stage-source").click();
              await waitFor(() => !document.querySelector("#review-panel").hidden, "review");
              document.querySelector("#confirm-save").click();
              await waitFor(() => [...document.querySelectorAll("#customization-list .list-row")]
                .some(row => row.querySelector(".item-select")?.textContent.includes(name)), "saved row");
              done({saved: true});
            } catch (error) { done({error: String(error)}); }
          })();
        """,
        "args": [source, name],
    })
    assert result.get("saved") is True, result


def run_test(webdriver_binary):
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), FixtureHandler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    fixture_port = server.server_port
    profile = tempfile.TemporaryDirectory(prefix="gribble-youtube-")
    webdriver, driver_port = helpers["launch_webdriver"](webdriver_binary, "--headless", "--profile-path", profile.name)
    try:
        session = helpers["create_session"](driver_port)
        command(driver_port, session, "POST", "timeouts", {"script": 20000, "pageLoad": 30000})
        command(driver_port, session, "POST", "url", {"url": "about:customization"})

        source_path = Path(__file__).parents[2] / "Base/res/ladybird/userscripts/youtube-windowed-fullscreen.user.js"
        source = source_path.read_text()
        source = source.replace("// @match https://www.youtube.com/*", f"// @match http://127.0.0.1:{fixture_port}/*")
        source = source.replace("// @match https://youtube.com/*", "")
        source = source.replace("// @name YouTube Windowed Fullscreen", "// @name YouTube Windowed Fullscreen Fixture")
        shipped_host_check = 'const isYouTubeHost = () => location.hostname === "youtube.com" || location.hostname === "www.youtube.com";'
        fixture_host_check = f'const isYouTubeHost = () => location.hostname === "127.0.0.1" && location.port === "{fixture_port}";'
        assert shipped_host_check in source, "Shipped host guard changed; review the explicit test-only substitution"
        source = source.replace(shipped_host_check, fixture_host_check)
        install_fixture_script(driver_port, session, source, "YouTube Windowed Fullscreen Fixture")

        command(driver_port, session, "POST", "url", {"url": f"http://127.0.0.1:{fixture_port}/watch?v=abcdefghijk"})
        result = command(driver_port, session, "POST", "execute/async", {"script": """
          const done=arguments[0];
          const waitFor=(predicate,label)=>new Promise((resolve,reject)=>{
            const end=Date.now()+10000;
            const tick=()=>predicate()?resolve():Date.now()>end?reject(new Error('timeout: '+label)):setTimeout(tick,20);
            tick();
          });
          (async()=>{
            try {
              const check=(value,message)=>{if(!value)throw new Error(message);};
              await waitFor(()=>document.querySelector('[data-ladybird-windowed-fullscreen]'),'initial control');
              const button=()=>document.querySelector('[data-ladybird-windowed-fullscreen]');
              const video=window.__fixtureVideo;
              const originalVolume=video.volume, originalMuted=video.muted;
              const originalVideoStyle=video.style.cssText;
              const originalFullBleedStyle=document.querySelector('#full-bleed-container').style.cssText;
              const originalMastheadStyle=document.querySelector('#masthead-container').style.cssText;
              const originalPageManagerStyle=document.querySelector('ytd-page-manager').style.cssText;
              const originalScroll=window.scrollY;
              const beforeHandles=window.__opened||0;
              button().click();
              await waitFor(()=>button()?.getAttribute('aria-pressed')==='true','windowed mode entry');
              await waitFor(()=>Math.abs(document.querySelector('#movie_player').getBoundingClientRect().height-innerHeight)<2,'viewport-height player');
              const player=document.querySelector('#movie_player').getBoundingClientRect();
              const videoRect=video.getBoundingClientRect();
              const below=document.querySelector('#below').getBoundingClientRect();
              check(Math.abs(player.top)<2 && Math.abs(player.left)<2 && Math.abs(player.width-innerWidth)<2,'player does not fill viewport origin/width');
              check(Math.abs(player.height-innerHeight)<2,'player does not fill viewport height');
              check(document.querySelector('ytd-page-manager').style.marginTop==='0px','page-manager top offset was not removed during the mode');
              check(window.scrollY===0,'entry did not align the player with the viewport origin');
              check(Math.abs(videoRect.top)<2 && Math.abs(videoRect.left)<2 && Math.abs(videoRect.width-innerWidth)<2 && Math.abs(videoRect.height-innerHeight)<2,'video retained native centering offsets or failed to fill the player box');
              check(below.top >= player.bottom-1,'below content was removed/overlapped');
              check(document.documentElement.scrollWidth<=document.documentElement.clientWidth+1,'viewport sizing introduced horizontal overflow');
              check(getComputedStyle(document.body).overflowY!=='hidden','page scrolling was trapped');
              const moviePlayer=document.querySelector('#movie_player');
            const masthead=document.querySelector('#masthead-container');
            const belowContent=document.querySelector('#below');
            // A programmatic click leaves the pointer wherever WebDriver placed it. Exercise both hover states
            // and wait for the shipped masthead transition to reach its destination.
            moviePlayer.dispatchEvent(new MouseEvent('mouseenter',{relatedTarget:belowContent}));
            await waitFor(()=>Math.abs(masthead.getBoundingClientRect().top)<2,'masthead revealed over player');
            moviePlayer.classList.add('ytp-autohide');
            await waitFor(()=>masthead.getBoundingClientRect().bottom<2,'masthead concealed on player inactivity');
            moviePlayer.classList.remove('ytp-autohide');
            await waitFor(()=>Math.abs(masthead.getBoundingClientRect().top)<2,'masthead revealed again on player activity');
            moviePlayer.dispatchEvent(new MouseEvent('mouseleave',{relatedTarget:masthead}));
            masthead.dispatchEvent(new MouseEvent('mouseenter',{relatedTarget:moviePlayer}));
            check(masthead.style.top==='0px','masthead hid when pointer moved from player onto it');
            masthead.dispatchEvent(new MouseEvent('mouseleave',{relatedTarget:belowContent}));
            await waitFor(()=>masthead.getBoundingClientRect().bottom<2,'masthead concealed after pointer left');
              check(video===window.__fixtureVideo && video.volume===originalVolume && video.muted===originalMuted,'video node, mute state, or volume changed');
              check(!document.fullscreenElement && (window.__opened||0)===beforeHandles,'native fullscreen or a new window was used');
              document.querySelector('#below').scrollIntoView();
              check(window.scrollY > 0 && document.querySelector('#below').getBoundingClientRect().top < innerHeight,'below content is not reachable by ordinary scrolling');
              window.scrollTo(0,56);
              window.dispatchEvent(new Event('resize'));
              await new Promise(resolve=>requestAnimationFrame(resolve));
              check(document.querySelector('#full-bleed-container').style.height===innerHeight+'px','resize did not reapply viewport height');

              // Replace YouTube's right-control strip and ensure the script restores one button.
              const controls=document.querySelector('.ytp-right-controls');
              const replacement=controls.cloneNode(false);
              replacement.innerHTML='<div class="ytp-right-controls-left"></div><div class="ytp-right-controls-right"><button class="ytp-button ytp-size-button" aria-label="Theater mode"></button><button class="ytp-button ytp-fullscreen-button" aria-label="Fullscreen"></button></div>';
              replacement.querySelector('.ytp-size-button').addEventListener('click',()=>toggleTheater());
              controls.replaceWith(replacement);
              await waitFor(()=>replacement.querySelector('[data-ladybird-windowed-fullscreen]'),'control replacement recovery');
              check(document.querySelectorAll('[data-ladybird-windowed-fullscreen]').length===1,'duplicate control was injected');

              // Escape leaves editable targets and open YouTube popups to their native handlers.
              const input=document.createElement('input'); document.body.append(input); input.focus();
              input.dispatchEvent(new KeyboardEvent('keydown',{key:'Escape',bubbles:true,cancelable:true}));
              check(button()?.getAttribute('aria-pressed')==='true','Escape from an editor closed windowed mode');
              input.remove();
              const popup=document.createElement('div'); popup.className='ytp-popup'; popup.style.cssText='position:absolute;width:100px;height:40px'; document.body.append(popup);
              popup.dispatchEvent(new KeyboardEvent('keydown',{key:'Escape',bubbles:true,cancelable:true}));
              check(button()?.getAttribute('aria-pressed')==='true','Escape from a native popup closed windowed mode');
              popup.remove();
              document.body.dispatchEvent(new KeyboardEvent('keydown',{key:'Escape',bubbles:true,cancelable:true}));
              await waitFor(()=>replacement.querySelector('[data-ladybird-windowed-fullscreen]')?.getAttribute('aria-pressed')==='false','Escape exit');
              check(document.querySelector('#full-bleed-container').style.cssText===originalFullBleedStyle,'player inline layout was not restored');
              check(document.querySelector('#masthead-container').style.cssText===originalMastheadStyle,'masthead inline layout was not restored');
              check(document.querySelector('ytd-page-manager').style.cssText===originalPageManagerStyle,'page-manager offset was not restored');
              check(video.style.cssText===originalVideoStyle,'video inline centering/style was not restored');
              check(!document.querySelector('ytd-watch-flexy').hasAttribute('theater'),'native theater state was not restored');
              check(window.scrollY===originalScroll,'exit did not restore the original scroll position');

              replacement.querySelector('[data-ladybird-windowed-fullscreen]').click();
              await waitFor(()=>replacement.querySelector('[data-ladybird-windowed-fullscreen]')?.getAttribute('aria-pressed')==='true','second entry');
              replacement.querySelector('.ytp-size-button').click();
              await waitFor(()=>replacement.querySelector('[data-ladybird-windowed-fullscreen]')?.getAttribute('aria-pressed')==='false','native theater exit');
              check(!document.querySelector('ytd-watch-flexy').hasAttribute('theater'),'native theater exit left custom viewport styles active');
              replacement.querySelector('[data-ladybird-windowed-fullscreen]').click();
              await waitFor(()=>replacement.querySelector('[data-ladybird-windowed-fullscreen]')?.getAttribute('aria-pressed')==='true','third entry');
              history.pushState({},'', '/next');
              document.dispatchEvent(new Event('yt-navigate-start'));
              await waitFor(()=>!document.querySelector('[data-ladybird-windowed-fullscreen]'),'SPA navigation cleanup');
              await waitFor(()=>!document.querySelector('ytd-watch-flexy').hasAttribute('theater'),'SPA theater cleanup');
              check(!document.querySelector('ytd-watch-flexy').hasAttribute('theater'),'SPA cleanup restored native layout');
              history.pushState({},'', '/watch?v=abcdefghijk');
              document.dispatchEvent(new Event('yt-navigate-finish'));
              await waitFor(()=>document.querySelector('[data-ladybird-windowed-fullscreen]'),'SPA watch-page remount');
              const nativeTheaterButton=replacement.querySelector('.ytp-size-button');
              nativeTheaterButton.click();
              await waitFor(()=>document.querySelector('ytd-watch-flexy').hasAttribute('theater')
                && document.querySelector('#full-bleed-container').contains(document.querySelector('#movie_player')),'pre-existing native theater mode');
              window.scrollTo(0,120);
              const scrolledTheaterPosition=window.scrollY;
              check(scrolledTheaterPosition>0,'fixture could not establish a scrolled native-theater starting point');
              replacement.querySelector('[data-ladybird-windowed-fullscreen]').click();
              await waitFor(()=>replacement.querySelector('[data-ladybird-windowed-fullscreen]')?.getAttribute('aria-pressed')==='true','entry from native theater');
              await waitFor(()=>Math.abs(document.querySelector('#movie_player').getBoundingClientRect().top)<2,'existing-theater player origin');
              check(window.scrollY===0,'existing-theater entry did not align the player at scroll origin');
              replacement.querySelector('[data-ladybird-windowed-fullscreen]').click();
              await waitFor(()=>replacement.querySelector('[data-ladybird-windowed-fullscreen]')?.getAttribute('aria-pressed')==='false','existing-theater exit');
              check(document.querySelector('ytd-watch-flexy').hasAttribute('theater'),'exit did not preserve pre-existing theater mode');
              check(window.scrollY===scrolledTheaterPosition,'existing-theater exit did not restore its prior scroll position');
              nativeTheaterButton.click();
              await waitFor(()=>!document.querySelector('ytd-watch-flexy').hasAttribute('theater'),'fixture native theater cleanup');
              done({ok:true, viewport:[innerWidth,innerHeight], player:{x:player.x,y:player.y,width:player.width,height:player.height}, belowTop:below.top, sameVideoNodeAndProperties:true, playbackNotExercised:true, scrolling:true, replacement:true, nativeTheaterExit:true, spa:true, restored:true, preExistingTheaterScrollRestored:true});
            } catch(error) { done({error:String(error), stack:error?.stack||''}); }
          })();
        """, "args": []})
        assert result.get("ok") is True, result
    finally:
        server.shutdown()
        webdriver.terminate()
        try:
            webdriver.wait(timeout=5)
        except subprocess.TimeoutExpired:
            webdriver.kill()
            webdriver.wait()
        profile.cleanup()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    run_test(parser.parse_args().webdriver_binary)


if __name__ == "__main__":
    main()
