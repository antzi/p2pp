(function () {
  "use strict";
  var status = document.getElementById("release-status");
  var lang = document.documentElement.getAttribute("data-lang") || "en";
  var bg = lang === "bg";
  var cards = {
    linux: document.getElementById("card-linux"),
    android: document.getElementById("card-android")
  };

  function detectPlatform() {
    var ua = navigator.userAgent || "";
    if (/Android/i.test(ua)) return "android";
    if (/Linux/i.test(ua) && !/Android/i.test(ua)) return "linux";
    return "";
  }

  var platform = detectPlatform();
  if (platform && cards[platform]) {
    cards[platform].classList.add("recommended");
    if (status) {
      status.textContent = platform === "android"
        ? (bg ? "Препоръчано за това устройство: Android APK." : "Recommended for this device: Android APK.")
        : (bg ? "Препоръчано за това устройство: Linux пакети за настолен компютър." : "Recommended for this device: Linux desktop packages.");
    }
  }

  var assetMarkers = Array.prototype.slice.call(
    document.querySelectorAll("[data-release-asset]"));

  async function loadLatestRelease() {
    try {
      var res = await fetch("https://api.github.com/repos/antzi/p2pp/releases/latest", {
        headers: { "Accept": "application/vnd.github+json" },
        cache: "no-store"
      });
      if (!res.ok) throw new Error("HTTP " + res.status);
      var release = await res.json();
      var assets = release.assets || [];
      var updated = 0;
      assetMarkers.forEach(function (link) {
        var pattern;
        try { pattern = new RegExp(link.getAttribute("data-release-asset")); }
        catch (e) { return; }
        var match = assets.find(function (asset) {
          return pattern.test(asset.name || "");
        });
        if (!match || !match.browser_download_url) return;
        link.href = match.browser_download_url;
        link.title = match.name + " (" + Math.round((match.size || 0) / 1048576) + " MB)";
        updated += 1;
      });
      if (status) {
        var label = release.tag_name || release.name || "latest";
        var locale = bg ? "bg-BG" : undefined;
        var date = release.published_at ? new Date(release.published_at).toLocaleDateString(locale) : "";
        status.textContent = bg
          ? ("Последно публикувано издание: " + label + (date ? " · " + date : "") +
             " · " + updated + " директни връзки за изтегляне, намерени в GitHub Releases.")
          : ("Latest published release: " + label + (date ? " · " + date : "") +
             " · " + updated + " direct download link(s) resolved from GitHub Releases.");
      }
    } catch (e) {
      if (status) {
        status.innerHTML = bg
          ? 'Неуспешно зареждане на метаданните за последното издание от GitHub. Използвайте директно <a href="https://github.com/antzi/p2pp/releases/latest">страницата с изданията в GitHub</a>.'
          : 'Could not load the latest release metadata from GitHub. ' +
            'Use the <a href="https://github.com/antzi/p2pp/releases/latest">GitHub Releases page</a>.';
      }
    }
  }

  loadLatestRelease();
})();
