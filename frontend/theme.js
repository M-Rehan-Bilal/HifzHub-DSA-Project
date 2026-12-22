"use strict";

/* ==========================================================================
   HifzHub · theme switch (dark and light)
   Loaded in <head>, so the saved theme is applied before the first paint.
   Any element with [data-theme-toggle] flips the theme when clicked.
   ========================================================================== */

(() => {
  const STORAGE_KEY = "hifzhub-theme";
  const root = document.documentElement;
  const systemLight = window.matchMedia("(prefers-color-scheme: light)");
  const THEME_COLORS = { dark: "#0d1512", light: "#f5f5ef" };

  const readSaved = () => {
    try {
      const value = localStorage.getItem(STORAGE_KEY);
      return value === "light" || value === "dark" ? value : null;
    } catch {
      return null;
    }
  };

  const current = () => (root.dataset.theme === "light" ? "light" : "dark");

  // Keeps every toggle's state in step with the theme, and updates the
  // browser's theme colour (used by the mobile address bar).
  function syncToggles() {
    const light = current() === "light";
    for (const toggle of document.querySelectorAll("[data-theme-toggle]")) {
      toggle.setAttribute("aria-checked", String(light));
      toggle.title = light ? "Switch to dark mode" : "Switch to light mode";
    }
    document
      .querySelector('meta[name="theme-color"]')
      ?.setAttribute("content", THEME_COLORS[current()]);
  }

  function applyTheme(theme, { save = false } = {}) {
    root.dataset.theme = theme;
    if (save) {
      try {
        localStorage.setItem(STORAGE_KEY, theme);
      } catch {
        // Storage may be blocked. The theme still changes for this visit.
      }
    }
    syncToggles();
  }

  // Start with the saved choice, or the device setting if there is none.
  applyTheme(readSaved() ?? (systemLight.matches ? "light" : "dark"));

  document.addEventListener("click", event => {
    if (!event.target.closest("[data-theme-toggle]")) return;
    applyTheme(current() === "light" ? "dark" : "light", { save: true });
  });

  // Follows the device setting until the person makes their own choice.
  systemLight.addEventListener("change", event => {
    if (!readSaved()) applyTheme(event.matches ? "light" : "dark");
  });

  // Keeps other open HifzHub tabs in step.
  window.addEventListener("storage", event => {
    if (event.key === STORAGE_KEY && (event.newValue === "light" || event.newValue === "dark")) {
      applyTheme(event.newValue);
    }
  });

  document.addEventListener("DOMContentLoaded", syncToggles);
})();