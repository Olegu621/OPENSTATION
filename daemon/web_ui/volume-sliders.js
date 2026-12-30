// Range inputs in Android WebView can send "input" as soon as a finger touches
// the track, before the browser decides whether to scroll. Hit-test on the
// containing row so that a scroll never produces even a temporary volume write.
window.bindVolumeSlider = function (slider) {
  if (!slider || !window.PointerEvent) return;
  const row = slider.parentElement;
  const eq = row.matches(".eq-slider-wrap, .dsp-eq16-track");
  if (eq) slider.setAttribute("aria-orientation", "vertical");
  const vertical = eq || slider.getAttribute("aria-orientation") === "vertical";
  let drag = null;
  // The actual range still handles keyboard and accessibility actions.
  slider.style.pointerEvents = "none";
  row.style.touchAction = vertical && !eq ? "none" : "pan-y pinch-zoom";
  // The phone app interprets a horizontal swipe on an empty row as a tab change.
  // An EQ track shares its axis with scrolling. Only claim the exact thumb,
  // while a gesture on the rest of the track keeps native vertical scrolling.
  row.addEventListener("touchstart", e => {
    if (e.target !== row) return;
    e.stopPropagation();
    if (eq && drag && e.touches.length === 1 && e.cancelable) e.preventDefault();
  }, {passive:!eq});

  row.addEventListener("pointerdown", e => {
    if (e.target !== row || !e.isPrimary || e.button !== 0 || slider.disabled) return;
    const box = slider.getBoundingClientRect();
    const min = Number(slider.min || 0);
    const max = Number(slider.max || 100);
    const start = slider.valueAsNumber;
    const fraction = (start - min) / (max - min);
    // The vertical quick control draws its own marker, inset at either end.
    const thumb = parseFloat(getComputedStyle(slider).getPropertyValue("--volume-thumb")) || 22;
    const length = (vertical ? box.height : box.width) - thumb;
    if (length <= 0 || !Number.isFinite(fraction)) return;
    const offset = thumb / 2 + fraction * length;
    const center = eq ? box.bottom - offset
      : vertical ? box.bottom - Math.max(11, Math.min(box.height - 11, fraction * box.height))
      : box.left + offset;
    const pad = eq ? thumb / 2 + 2 : e.pointerType === "mouse" ? 13 : 19;
    const axis = vertical ? e.clientY : e.clientX;
    const cross = vertical ? e.clientX : e.clientY;
    const middle = vertical ? box.left + box.width / 2 : box.top + box.height / 2;
    if (Math.abs(axis - center) > pad || Math.abs(cross - middle) > (vertical ? box.width / 2 : pad)) return;
    drag = { id:e.pointerId, axis, cross, start, scale:(max - min) / length, moving:false };
    row.setPointerCapture(e.pointerId);
    if (eq && slider.classList.contains("dsp-eq16-slider")) slider.dataset.eq16Dragging = "1";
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
      if (Math.max(Math.abs(delta), across) < (e.pointerType === "mouse" ? 1 : 10)) return;
      if (Math.abs(delta) <= across * (e.pointerType === "mouse" ? 1.2 : 1.6)) {
        drag = null;
        if (eq) delete slider.dataset.eq16Dragging;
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
    if (eq) delete slider.dataset.eq16Dragging;
    if (done.moving && slider.valueAsNumber !== done.start) {
      slider.dispatchEvent(new Event("change", {bubbles:true}));
    }
  }
  for (const name of ["pointerup", "pointercancel", "lostpointercapture"]) row.addEventListener(name, finish);
};

// Track seeking intentionally accepts taps. All settings use thumb-only drags.
window.bindSettingSliders = root => {
  root.querySelectorAll('input[type="range"]:not([data-mini="seek"])').forEach(window.bindVolumeSlider);
};
window.bindSettingSliders(document);
