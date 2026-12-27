(function () {
  "use strict";

  var SUPPORTED = ["en", "bg"];
  var DEFAULT_LANG = "en";
  var MANUAL_KEY = "peeria_lang_manual";
  var REPORTED_KEY = "peeria_lang_reported";
  var PAGES = {
    index: "index.html",
    download: "download.html",
    contact: "contact.html",
    compare: "compare.html",
    docs: "docs.html",
    privacy: "privacy.html",
    disclaimer: "disclaimer.html",
    news: "news.html",
    freedom: "freedom.html",
    ai_disclosure: "ai-disclosure.html"
  };

  var docEl = document.documentElement;
  var site = docEl.getAttribute("data-site") ||
             (location.hostname.indexOf("peeria.net") >= 0 ? "net" : "social");
  var page = docEl.getAttribute("data-page") || "index";
  var current = docEl.getAttribute("data-lang") || "en";
  if (SUPPORTED.indexOf(current) < 0)
    current = DEFAULT_LANG;

  function readManual() {
    try { return localStorage.getItem(MANUAL_KEY) || ""; } catch (e) { return ""; }
  }
  function writeManual(value) {
    try { localStorage.setItem(MANUAL_KEY, value); } catch (e) {}
  }
  function browserLanguages() {
    if (Array.isArray(navigator.languages) && navigator.languages.length > 0)
      return navigator.languages.map(String);
    if (navigator.language)
      return [String(navigator.language)];
    return ["en"];
  }
  function browserChoice() {
    var langs = browserLanguages();
    for (var i = 0; i < langs.length; i++) {
      var tag = langs[i].toLowerCase();
      if (tag.indexOf("bg") === 0) return "bg";
      if (tag.indexOf("en") === 0) return "en";
    }
    return DEFAULT_LANG;
  }
  function browserPrimary() {
    var tag = browserLanguages()[0].toLowerCase();
    var match = tag.match(/^[a-z]{2,3}/);
    return match ? match[0] : "unknown";
  }
  function cleanSearch() {
    try {
      var params = new URLSearchParams(location.search);
      params.delete("lang");
      var query = params.toString();
      return query ? "?" + query : "";
    } catch (e) {
      return location.search;
    }
  }
  function targetUrl(lang) {
    var file = PAGES[page] || (page + ".html");
    var prefix = lang === "bg" ? "/bg/" : "/";
    if (site === "net")
      return prefix + "index.html";
    return prefix + file;
  }
  function reportPreference(selected, source) {
    var browser = browserPrimary();
    var stamp = browser + "|" + selected + "|" + source;
    try {
      if (localStorage.getItem(REPORTED_KEY) === stamp) return;
      localStorage.setItem(REPORTED_KEY, stamp);
    } catch (e) {}
    var payload = JSON.stringify({
      browser: browser,
      selected: selected,
      source: source
    });
    try {
      if (navigator.sendBeacon) {
        var blob = new Blob([payload], { type: "application/json" });
        if (navigator.sendBeacon("/api/lang/pref", blob)) return;
      }
    } catch (e) {}
    try {
      fetch("/api/lang/pref", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: payload,
        keepalive: true
      }).catch(function () {});
    } catch (e) {}
  }

  // Query override (?lang=bg) behaves like a manual selection and is stored.
  var queryLang = "";
  try {
    queryLang = (new URLSearchParams(location.search).get("lang") || "").toLowerCase();
  } catch (e) {}
  if (SUPPORTED.indexOf(queryLang) >= 0) writeManual(queryLang);

  var manual = readManual();
  var detected = browserChoice();
  // A direct visit to a /bg/ page is preserved unless the user picked English.
  var selected = SUPPORTED.indexOf(manual) >= 0 ? manual
               : (current === "bg" ? "bg" : detected);
  var source = (SUPPORTED.indexOf(manual) >= 0 || SUPPORTED.indexOf(queryLang) >= 0) ? "manual" : "browser";

  if (selected !== current && (source === "manual" || current === DEFAULT_LANG)) {
    var target = targetUrl(selected) + cleanSearch() + location.hash;
    if (target !== location.pathname + location.search + location.hash)
      location.replace(target);
    return;
  }

  if (queryLang && SUPPORTED.indexOf(queryLang) >= 0 && window.history && history.replaceState) {
    try {
      history.replaceState(null, "", location.pathname + cleanSearch() + location.hash);
    } catch (e) {}
  }

  reportPreference(selected, source);

  document.addEventListener("DOMContentLoaded", function () {
    var selectors = Array.prototype.slice.call(
      document.querySelectorAll("[data-lang-select]"));
    selectors.forEach(function (select) {
      select.value = current;
      select.addEventListener("change", function () {
        var value = select.value;
        if (SUPPORTED.indexOf(value) < 0) return;
        writeManual(value);
        reportPreference(value, "manual");
        var target = targetUrl(value) + cleanSearch() + location.hash;
        if (target !== location.pathname + location.search + location.hash)
          location.href = target;
      });
    });
  });
})();
