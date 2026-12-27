// Range inputs in Android WebView can send "input" as soon as a finger touches
// the track, before the browser decides whether to scroll. Hit-test on the
// containing row so that a scroll never produces even a temporary volume write.
window.bindVolumeSlider = function (slider) {
  if (!slider || !window.PointerEvent) return;
  const row = slider.parentElement;
  const vertical = slider.getAttribute("aria-orientation") === "vertical";
  let drag = null;
  // The actual range still handles keyboard and accessibility actions.
  slider.style.pointerEvents = "none";
  row.style.touchAction = vertical ? "none" : "pan-y pinch-zoom";
  // The phone app interprets a horizontal swipe on an empty row as a tab change.
  // Keep this passive so scrolling the page remains browser-controlled.
  row.addEventListener("touchstart", e => {
    if (e.target === row) e.stopPropagation();
  }, {passive:true});

  row.addEventListener("pointerdown", e => {
    if (e.target !== row || !e.isPrimary || e.button !== 0 || slider.disabled) return;
    const box = slider.getBoundingClientRect();
    const min = Number(slider.min);
    const max = Number(slider.max);
    const start = slider.valueAsNumber;
    const fraction = (start - min) / (max - min);
    // The vertical quick control draws its own marker, inset at either end.
    const thumb = vertical ? 22 : parseFloat(getComputedStyle(slider).getPropertyValue("--volume-thumb")) || 22;
    const length = (vertical ? box.height : box.width) - thumb;
    if (length <= 0 || !Number.isFinite(fraction)) return;
    const center = vertical ? box.bottom - Math.max(11, Math.min(box.height - 11, fraction * box.height))
      : box.left + thumb / 2 + fraction * length;
    const pad = e.pointerType === "mouse" ? 13 : 22;
    const axis = vertical ? e.clientY : e.clientX;
    const cross = vertical ? e.clientX : e.clientY;
    const middle = vertical ? box.left + box.width / 2 : box.top + box.height / 2;
    if (Math.abs(axis - center) > pad || Math.abs(cross - middle) > (vertical ? box.width / 2 : pad)) return;
    drag = { id:e.pointerId, axis, cross, start, scale:(max - min) / length, moving:false };
    row.setPointerCapture(e.pointerId);
    if (e.pointerType === "mouse") {
      e.preventDefault();
      slider.focus({preventScroll:true});
    }
  });

  row.addEventListener("pointermove", e => {
    if (!drag || drag.id !== e.pointerId || slider.disabled) return;
    const delta = vertical ? drag.axis - e.clientY : e.clientX - drag.axis;
    if (!drag.moving) {
      const across = Math.abs((vertical ? e.clientX : e.clientY) - drag.cross);
      if (Math.max(Math.abs(delta), across) < (e.pointerType === "mouse" ? 1 : 7)) return;
      if (Math.abs(delta) <= across * 1.2) {
        drag = null;
        return;
      }
      drag.moving = true;
    }
    // Use relative displacement, preserving the initial offset inside the thumb.
    const previous = slider.value;
    slider.valueAsNumber = drag.start + delta * drag.scale;
    if (slider.value !== previous) slider.dispatchEvent(new Event("input", {bubbles:true}));
  });

  function finish(e) {
    if (!drag || drag.id !== e.pointerId) return;
    const done = drag;
    drag = null;
    if (done.moving && slider.valueAsNumber !== done.start) {
      slider.dispatchEvent(new Event("change", {bubbles:true}));
    }
  }
  for (const name of ["pointerup", "pointercancel", "lostpointercapture"]) row.addEventListener(name, finish);
};

for (const id of ["dashVol", "sysVol", "volQuick", "alarmVolume", "timerVolume",
  "assistantVolume", "assistantMinVolume", "assistantVolumeOffset", "uiVolumeStep", "astVoiceVolStep",
  "wooferVol", "tweetersVol", "hpVol"]) {
  window.bindVolumeSlider(document.getElementById(id));
}
