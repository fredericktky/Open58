// Draws a feed's pictures at the screen's pace: of those that came since the last refresh only the newest. Drawing each as it
// came (six feeds at 90 a second on a 60 Hz screen) kept the GPU from putting anything on the screen in time.
// Strips (low latency) are taken as they come, each holding only its own lines, and what is there by the next refresh is
// shown with it: no later than if each were put on the canvas at once, which made nine times the work of it.
// draw(buf, pkt, show): show false for a strip; present(): shows the strips drawn since. raf, hidden: for the tests.
export function createLatestFrame(draw, present, { raf = (f) => requestAnimationFrame(f), hidden = () => document.hidden } = {}) {
  let next = null, asked = false, strips = false;
  const show = () => {
    if (next) {
      const { buf, pkt } = next;
      next = null;
      draw(buf, pkt, true);
    }
    if (strips) present();
    strips = false;
  };
  const refresh = () => {
    asked = false;
    show();
  };
  return {
    put(buf, pkt) {
      if (pkt.kind === 'strip' || pkt.y0 > 0 || !pkt.isFrameEnd) { // (after a whole one still waiting, if any)
        if (next) show();
        draw(buf, pkt, false);
        strips = true;
      } else {
        next = { buf, pkt };
      }
      if (asked) return;
      if (hidden()) { show(); return; } // (a hidden page gets no refreshes)
      asked = true;
      raf(refresh);
    },
    clear() { next = null, strips = false; },
  };
}
