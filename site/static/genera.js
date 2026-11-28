/* SPDX-License-Identifier: MIT
 *
 * genera.js — Minimal interactive behavior for the Genera-styled static site:
 *   1. BOW (Black-on-White) / WOB (White-on-Black) polarity toggle persisted in localStorage.
 *   2. Live Genera Who-Line mouse documentation text on link/button hover.
 *   3. Instant client-side sidebar & docs-index filter.
 *   4. Screenshot click-to-zoom lightbox.
 */
(function () {
  "use strict";

  var html = document.documentElement;
  var toggleBtn = document.getElementById("polarity-toggle");
  var polarityTag = document.getElementById("wholine-polarity");
  var mouseDoc = document.getElementById("wholine-mouse");
  var defaultMouseDoc = mouseDoc ? mouseDoc.textContent : "";

  function applyTheme(theme) {
    if (theme === "wob") {
      html.setAttribute("data-theme", "wob");
      if (toggleBtn) toggleBtn.textContent = "Polarity: WOB";
      if (polarityTag) polarityTag.textContent = "WOB";
    } else {
      html.removeAttribute("data-theme");
      if (toggleBtn) toggleBtn.textContent = "Polarity: BOW";
      if (polarityTag) polarityTag.textContent = "BOW";
    }
  }

  try {
    var saved = localStorage.getItem("ivory-xl1200-polarity");
    if (saved === "wob" || saved === "bow") {
      applyTheme(saved);
    }
  } catch (_) {}

  if (toggleBtn) {
    toggleBtn.addEventListener("click", function () {
      var next = html.getAttribute("data-theme") === "wob" ? "bow" : "wob";
      applyTheme(next);
      try { localStorage.setItem("ivory-xl1200-polarity", next); } catch (_) {}
    });
  }

  /* Live Genera Mouse Documentation Line */
  if (mouseDoc) {
    document.addEventListener("mouseover", function (ev) {
      var el = ev.target && ev.target.closest ? ev.target.closest("a, button, img[data-zoom]") : null;
      if (!el) return;
      if (el.tagName === "A") {
        var label = (el.getAttribute("data-hint") || el.textContent || "").trim().replace(/\s+/g, " ");
        var href = el.getAttribute("href") || "";
        if (label.length > 64) label = label.slice(0, 61) + "...";
        mouseDoc.textContent = "L: Select \"" + label + "\" (" + href + ")";
      } else if (el.tagName === "BUTTON") {
        mouseDoc.textContent = "L: " + (el.getAttribute("data-hint") || el.textContent.trim());
      } else if (el.tagName === "IMG") {
        mouseDoc.textContent = "L: Inspect screenshot \"" + (el.getAttribute("alt") || "image") + "\"";
      }
    });
    document.addEventListener("mouseout", function (ev) {
      var el = ev.target && ev.target.closest ? ev.target.closest("a, button, img[data-zoom]") : null;
      if (el) mouseDoc.textContent = defaultMouseDoc;
    });
  }

  /* Sidebar / Docs Index Filter */
  var filterInput = document.getElementById("doc-filter");
  if (filterInput) {
    filterInput.addEventListener("input", function () {
      var q = filterInput.value.trim().toLowerCase();
      var items = document.querySelectorAll("[data-filter-item]");
      for (var i = 0; i < items.length; i++) {
        var text = (items[i].getAttribute("data-filter-text") || items[i].textContent || "").toLowerCase();
        items[i].style.display = (!q || text.indexOf(q) !== -1) ? "" : "none";
      }
    });
  }

  /* Screenshot Lightbox */
  var lb = document.getElementById("lightbox");
  var lbImg = document.getElementById("lightbox-img");
  var lbCap = document.getElementById("lightbox-cap");
  var lbClose = document.getElementById("lightbox-close");

  function closeLightbox() {
    if (lb) lb.classList.remove("open");
  }

  if (lb && lbImg) {
    document.addEventListener("click", function (ev) {
      var img = ev.target && ev.target.closest ? ev.target.closest("img[data-zoom], .doc-content img") : null;
      if (!img || img.id === "lightbox-img") return;
      lbImg.src = img.src;
      lbImg.alt = img.alt || "";
      if (lbCap) lbCap.textContent = img.alt || img.src;
      lb.classList.add("open");
    });
    lb.addEventListener("click", function (ev) {
      if (ev.target === lb) closeLightbox();
    });
    if (lbClose) lbClose.addEventListener("click", closeLightbox);
    document.addEventListener("keydown", function (ev) {
      if (ev.key === "Escape") closeLightbox();
    });
  }
})();
