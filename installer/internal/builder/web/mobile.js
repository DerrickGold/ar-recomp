// Chooses the touch layout before the page is styled. Loaded without `defer`
// from <head>, so it runs before the first paint and before the deferred
// interface scripts read the page's text keys.
//
// The touch layout is used inside the Android Builder app (its WebView adds
// "ActRaiserBuilderAndroid/" to the user agent) and on touch-first phones.
// ?view=mobile or ?view=desktop overrides the choice, for testing.
(() => {
  "use strict";
  const root = document.documentElement;
  const androidHost = /\bActRaiserBuilderAndroid\//.test(navigator.userAgent);
  const requested = new URLSearchParams(location.search).get("view");
  const touchPhone = matchMedia("(pointer: coarse) and (hover: none)").matches &&
    Math.min(screen.width, screen.height) <= 600;
  const mobile = requested === "mobile" || (requested !== "desktop" && (androidHost || touchPhone));
  if (androidHost) root.dataset.androidHost = "true";
  if (androidHost && /\bActRaiserBuilderTV\//.test(navigator.userAgent) && requested !== "mobile")
    root.dataset.androidTv = "true";
  if (!mobile) return;
  root.dataset.mobile = "true";

  // Shorter labels for the tab bar, and touch wording instead of "drop files
  // here". Swapped once the page is parsed, before i18n.js applies the text.
  const touchText = {
    "tab-mods": "builder.nav.mods_short",
    "tab-settings": "builder.nav.settings_short",
    "tab-progress": "builder.build.status_short",
    "rom-checklist-help": "builder.roms.touch_picker",
  };
  document.addEventListener("readystatechange", () => {
    if (document.readyState !== "interactive") return;
    for (const [id, key] of Object.entries(touchText)) {
      const element = document.getElementById(id);
      const target = element?.matches("[data-i18n]") ? element : element?.querySelector("[data-i18n]");
      target?.setAttribute("data-i18n", key);
    }
  }, {once: false});
})();
