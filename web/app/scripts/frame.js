// The photo frame page: draw progress, the countdown to the next photo, and photos dropped on the page.
(function () {
  "use strict";
  var el = function (id) { return document.getElementById(id); };
  // Browser clock minus the frame's, from the newest /progress event.
  var skew = 0;

  // ── Messages ──────────────────────────────────────────────────────────────
  // The server sends its own (#toast). These cover the cases where no page came back.
  function say(text) {
    var box = el("toast");
    if (!box) return;
    box.innerHTML = '<div class="toast toast-error"></div>';
    box.firstChild.textContent = text;
  }
  document.addEventListener("htmx:responseError", function (e) {
    var status = e.detail.xhr.status;
    say(status === 422 ? "Only JPEG and PNG photos can be added."
      : status === 413 ? "That upload is too large for the frame."
      : "The frame couldn't do that (error " + status + ").");
  });
  document.addEventListener("htmx:sendError", function () { say("Couldn't reach the frame."); });

  // ── Countdown ─────────────────────────────────────────────────────────────
  // "Next photo in m:ss" beside the photo's name, from the time in data-next (frame's clock).
  // The element is looked up every tick because htmx replaces it after a draw.
  function countdown() {
    var at = el("next-in");
    if (!at) return;
    var left = Math.round((Number(at.dataset.next) + skew - Date.now()) / 1000);
    at.textContent = left > 0
      ? " · Next photo in " + Math.floor(left / 60) + ":" + String(left % 60).padStart(2, "0")
      : " · Next photo any moment";
  }
  countdown();
  setInterval(countdown, 1000);

  // ── Drawing dialog ────────────────────────────────────────────────────────
  // Steps in order. Each /progress event moves the bar to the real step; between events it creeps
  // through that step's share (sized from how long it took last draw) and stops short of the next.
  // When the draw is done, Now showing and Photos are replaced in place by one request.
  var ORDER = ["render", "setup", "send", "refresh"];
  var LABELS = {
    render: "Preparing the photo", waiting: "Waiting for the current drawing to finish",
    setup: "Waking the panel", send: "Sending the image", refresh: "Panel refreshing"
  };
  var STEPS = {}, TOTAL = 0;
  function plan(expect) {
    var at = 0;
    STEPS = {};
    ORDER.forEach(function (k) {
      var secs = Math.max(0.5, (expect && expect[k] || 0) / 1000);
      STEPS[k] = {at: at, secs: secs};
      at += secs;
    });
    STEPS.waiting = {at: STEPS.setup.at, secs: 0};
    TOTAL = at;
  }
  var dlg = el("drawing");
  var cur = null, hidden = false;
  // The draw the page already shows: the `started` of the last finished draw it heard of.
  var shown = null;

  function tick() {
    if (!cur) return;
    var s = STEPS[cur.step] || STEPS.render;
    var inStep = (Date.now() - cur.stepStarted) / 1000;
    var pos = s.at + (s.secs ? Math.min(inStep / s.secs, 0.95) * s.secs : 0);
    el("drawing-bar").style.width = (100 * pos / TOTAL).toFixed(1) + "%";
    var left = Math.max(1, Math.round(TOTAL - pos));
    el("drawing-left").textContent = cur.step === "waiting" ? "" : "about " + left + " s left";
  }

  function finished(p) {
    var was = cur;
    cur = null;
    if (dlg.open) dlg.close();
    hidden = false;
    if (was && p.step === "error") say("Couldn't draw " + p.photo + ": " + p.message);
    // Refresh when a draw ended while the page was open, or (after a dropped connection) when the
    // last draw is not the one the page shows. The first event of a visit only says the panel is idle.
    var stale = was || (shown !== null && shown !== p.started);
    shown = p.started;
    if (stale && p.step === "done" && window.htmx) {
      htmx.ajax("GET", "/sections", {target: "#now", swap: "outerHTML"});
    }
  }

  if (dlg && window.EventSource) {
    var es = new EventSource("/progress");
    es.addEventListener("progress", function (e) {
      var p = JSON.parse(e.data);
      skew = Date.now() - p.now;
      if (p.step === "done" || p.step === "error") return finished(p);
      var restarted = !cur || cur.started !== p.started;
      plan(p.expect);
      cur = {step: p.step, stepStarted: p.step_started + skew, started: p.started};
      if (restarted) hidden = false;
      el("drawing-photo").textContent = p.photo;
      el("drawing-step").textContent = LABELS[p.step] || LABELS.render;
      if (!hidden && !dlg.open) dlg.showModal();
      tick();
    });
    dlg.addEventListener("close", function () { if (cur) hidden = true; });
    setInterval(tick, 200);
  }

  // ── Dropped photos ────────────────────────────────────────────────────────
  // Drop JPEG/PNG files anywhere on the page: they go into the Add photos form, which uploads
  // them like any other (the server's message and the new photo list come back in place).
  // An image dragged out of another web page arrives as a link only, which the offline frame
  // can't fetch, so that gets an explanation.
  var zone = el("dropzone"), form = el("upload");
  if (zone && form && window.DataTransfer && window.htmx) {
    var msg = el("dropzone-msg"), depth = 0, busy = false, timer = null;
    var has = function (e, type) {
      var t = e.dataTransfer && e.dataTransfer.types;
      return !!t && Array.prototype.indexOf.call(t, type) >= 0;
    };
    var dragging = function (e) { return has(e, "Files") || has(e, "text/uri-list"); };
    var show = function (text, error) {
      clearTimeout(timer);
      msg.textContent = text;
      zone.classList.toggle("dropzone-error", !!error);
      zone.hidden = false;
    };
    var hide = function () { if (!busy) zone.hidden = true; };
    window.addEventListener("dragenter", function (e) {
      if (!dragging(e) || busy) return;
      depth++;
      show("Drop photos to add them to the frame's folder");
    });
    window.addEventListener("dragover", function (e) { if (dragging(e)) e.preventDefault(); });
    window.addEventListener("dragleave", function () { if (--depth <= 0) { depth = 0; hide(); } });
    zone.addEventListener("click", hide);
    window.addEventListener("drop", function (e) {
      if (!dragging(e)) return;
      e.preventDefault();
      depth = 0;
      if (busy) return;
      var all = Array.prototype.slice.call(e.dataTransfer.files || []);
      if (!all.length) return show("That image came from a web page as a link, and the frame can't download from the internet. Save it, then drag the file in.", true);
      var photos = new DataTransfer();
      all.forEach(function (f) {
        if (/^image\/(jpeg|png)$/.test(f.type) || /\.(jpe?g|png)$/i.test(f.name)) photos.items.add(f);
      });
      var n = photos.files.length, skipped = all.length - n;
      if (!n) return show("Only JPEG and PNG photos can be dropped. For HEIC, use Add photos, which converts it.", true);
      form.elements.files.files = photos.files;
      busy = true;
      show("Uploading " + (n === 1 ? photos.files[0].name : n + " photos") + "…");
      form.addEventListener("htmx:afterRequest", function () {
        busy = false;
        if (!skipped) return hide();
        show("Skipped " + skipped + " file(s) that weren't JPEG or PNG.");
        timer = setTimeout(hide, 3000);
      }, {once: true});
      htmx.trigger(form, "submit");
    });
  }
  // A sent form starts empty again.
  if (form) form.addEventListener("htmx:afterRequest", function (e) { if (e.detail.successful) form.reset(); });
})();
