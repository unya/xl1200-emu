/* SPDX-License-Identifier: MIT
 *
 * genera.js — Minimal interactive behavior for the Genera-styled static site:
 *   1. BOW (Black-on-White) / WOB (White-on-Black) polarity toggle, defaulting
 *      to OS prefers-color-scheme until explicitly overridden in localStorage.
 *   2. Live Genera Who-Line mouse documentation text on link/button hover.
 *   3. Instant client-side sidebar & docs-index filter.
 *   4. Screenshot click-to-zoom lightbox.
 */
(function () {
  "use strict";

  var STORAGE_KEY = "ivory-xl1200-polarity";
  var html = document.documentElement;
  var toggleBtn = document.getElementById("polarity-toggle");
  var polarityLabel = document.getElementById("polarity-label");
  var polarityTag = document.getElementById("wholine-polarity");
  var mouseDoc = document.getElementById("wholine-mouse");
  var defaultMouseDoc = mouseDoc ? mouseDoc.textContent : "";
  var darkQuery = window.matchMedia ? window.matchMedia("(prefers-color-scheme: dark)") : null;

  function getSavedTheme() {
    try {
      var saved = localStorage.getItem(STORAGE_KEY);
      if (saved === "wob" || saved === "bow") return saved;
    } catch (_) {}
    return null;
  }

  function resolveEffectiveTheme() {
    var saved = getSavedTheme();
    if (saved) return saved;
    if (darkQuery && darkQuery.matches) return "wob";
    return "bow";
  }

  function applyTheme(theme) {
    html.setAttribute("data-theme", theme);
    var label = theme === "wob" ? "WOB" : "BOW";
    if (polarityLabel) {
      polarityLabel.textContent = label;
    } else if (toggleBtn) {
      toggleBtn.textContent = "Polarity: " + label;
    }
    if (polarityTag) polarityTag.textContent = label;
  }

  applyTheme(resolveEffectiveTheme());

  if (darkQuery) {
    var onSystemChange = function (ev) {
      if (!getSavedTheme()) {
        applyTheme(ev.matches ? "wob" : "bow");
      }
    };
    if (typeof darkQuery.addEventListener === "function") {
      darkQuery.addEventListener("change", onSystemChange);
    } else if (typeof darkQuery.addListener === "function") {
      darkQuery.addListener(onSystemChange);
    }
  }

  if (toggleBtn) {
    toggleBtn.addEventListener("click", function () {
      var next = html.getAttribute("data-theme") === "wob" ? "bow" : "wob";
      applyTheme(next);
      try { localStorage.setItem(STORAGE_KEY, next); } catch (_) {}
    });
  }

  /* Mobile Top Navigation Drawer */
  var topbar = document.querySelector(".genera-topbar");
  var navToggle = document.getElementById("nav-toggle");
  var primaryNav = document.getElementById("primary-nav");

  function setNavOpen(open) {
    if (!topbar || !navToggle) return;
    topbar.classList.toggle("nav-open", open);
    navToggle.setAttribute("aria-expanded", open ? "true" : "false");
    navToggle.textContent = open ? "Close" : "Menu";
  }

  if (topbar && navToggle && primaryNav) {
    navToggle.addEventListener("click", function () {
      setNavOpen(!topbar.classList.contains("nav-open"));
    });
    primaryNav.addEventListener("click", function (ev) {
      if (ev.target && ev.target.closest && ev.target.closest("a")) {
        setNavOpen(false);
      }
    });
    document.addEventListener("click", function (ev) {
      if (topbar.classList.contains("nav-open") && !topbar.contains(ev.target)) {
        setNavOpen(false);
      }
    });
    document.addEventListener("keydown", function (ev) {
      if (ev.key === "Escape" && topbar.classList.contains("nav-open")) {
        setNavOpen(false);
      }
    });
  }

  /* Mobile Collapsible Docs Sidebar & On-This-Page TOC Panels */
  var panelToggles = document.querySelectorAll("[data-panel-toggle]");
  for (var pt = 0; pt < panelToggles.length; pt++) {
    (function (btn) {
      var panel = btn.closest(".docs-sidebar, .docs-toc");
      if (!panel) return;
      var caret = btn.querySelector(".docs-panel-caret");
      var setPanelOpen = function (open) {
        panel.classList.toggle("panel-open", open);
        btn.setAttribute("aria-expanded", open ? "true" : "false");
        if (caret) caret.textContent = open ? "[-]" : "[+]";
      };
      btn.addEventListener("click", function () {
        setPanelOpen(!panel.classList.contains("panel-open"));
      });
      if (panel.classList.contains("docs-toc")) {
        panel.addEventListener("click", function (ev) {
          if (ev.target && ev.target.closest && ev.target.closest("#TableOfContents a")) {
            setPanelOpen(false);
          }
        });
      }
    })(panelToggles[pt]);
  }

  /* Live Genera Mouse Documentation Line */
  if (mouseDoc) {
    document.addEventListener("mouseover", function (ev) {
      var el = ev.target && ev.target.closest ? ev.target.closest("a, button, img[data-zoom], [data-wholine]") : null;
      if (!el) return;
      if (el.hasAttribute("data-wholine")) {
        mouseDoc.textContent = el.getAttribute("data-wholine");
      } else if (el.tagName === "A") {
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
      var el = ev.target && ev.target.closest ? ev.target.closest("a, button, img[data-zoom], [data-wholine]") : null;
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

  /* In-Document Table of Contents Scroll-Spy */
  var tocNav = document.getElementById("TableOfContents");
  if (tocNav) {
    var tocLinks = tocNav.querySelectorAll("a[href^='#']");
    var tocPairs = [];
    for (var ti = 0; ti < tocLinks.length; ti++) {
      var targetId = decodeURIComponent(tocLinks[ti].getAttribute("href").slice(1));
      var heading = document.getElementById(targetId);
      if (heading) {
        tocPairs.push({ link: tocLinks[ti], heading: heading });
      }
    }
    if (tocPairs.length > 0) {
      var activeTocLink = null;
      var updateTocActive = function () {
        var threshold = 96;
        var chosen = tocPairs[0].link;
        for (var k = 0; k < tocPairs.length; k++) {
          if (tocPairs[k].heading.getBoundingClientRect().top <= threshold) {
            chosen = tocPairs[k].link;
          } else {
            break;
          }
        }
        if (chosen !== activeTocLink) {
          if (activeTocLink) activeTocLink.classList.remove("current");
          chosen.classList.add("current");
          activeTocLink = chosen;
        }
      };
      var tocTicking = false;
      window.addEventListener("scroll", function () {
        if (!tocTicking) {
          tocTicking = true;
          window.requestAnimationFrame(function () {
            tocTicking = false;
            updateTocActive();
          });
        }
      }, { passive: true });
      updateTocActive();
    }
  }

  /* Screenshot Lightbox */
  var lb = document.getElementById("lightbox");
  var lbImg = document.getElementById("lightbox-img");
  var lbCap = document.getElementById("lightbox-cap");
  var lbClose = document.getElementById("lightbox-close");

  function closeLightbox() {
    if (lb) lb.classList.remove("open");
    document.body.classList.remove("lightbox-open");
  }

  if (lb && lbImg) {
    document.addEventListener("click", function (ev) {
      var img = ev.target && ev.target.closest ? ev.target.closest("img[data-zoom], .doc-content img") : null;
      if (!img || img.id === "lightbox-img") return;
      lbImg.src = img.src;
      lbImg.alt = img.alt || "";
      if (lbCap) lbCap.textContent = img.alt || img.src;
      lb.classList.add("open");
      document.body.classList.add("lightbox-open");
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
