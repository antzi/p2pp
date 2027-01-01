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
  var torrentMarkers = Array.prototype.slice.call(
    document.querySelectorAll("[data-release-torrent]"));

  function matchReleasePattern(link, assets) {
    var pattern;
    try { pattern = new RegExp(link.getAttribute(link.hasAttribute("data-release-torrent")
      ? "data-release-torrent" : "data-release-asset")); }
    catch (e) { return null; }
    return assets.find(function (asset) {
      return pattern.test(asset.name || "");
    }) || null;
  }

  function renderTorrentManifest(manifest, assets) {
    var list = document.getElementById("release-bittorrent-list");
    if (!list || !manifest || !Array.isArray(manifest.artifacts)) return;
    var existing = list.querySelectorAll("[data-release-artifact-row]");
    existing.forEach(function (node) { node.remove(); });
    manifest.artifacts.forEach(function (item) {
      if (!item || !item.name) return;
      var li = document.createElement("li");
      li.setAttribute("data-release-artifact-row", "1");
      var info = document.createElement("span");
      var strong = document.createElement("strong");
      strong.textContent = item.name;
      var sub = document.createElement("span");
      sub.className = "small muted";
      sub.style.wordBreak = "break-all";
      sub.textContent = "WebSeed: " + (item.webseed || "");
      info.appendChild(strong);
      info.appendChild(document.createElement("br"));
      info.appendChild(sub);
      var links = document.createElement("span");
      links.className = "small";
      var torrentAsset = assets.find(function (asset) {
        return asset.name === item.torrent;
      });
      var tlink = document.createElement("a");
      tlink.href = (torrentAsset && torrentAsset.browser_download_url) ||
        "https://github.com/antzi/p2pp/releases/latest";
      tlink.textContent = ".torrent";
      var mlink = document.createElement("a");
      mlink.href = item.magnet || "https://github.com/antzi/p2pp/releases/latest";
      mlink.textContent = "magnet";
      links.appendChild(tlink);
      links.appendChild(document.createTextNode(" · "));
      links.appendChild(mlink);
      li.appendChild(info);
      li.appendChild(links);
      list.appendChild(li);
    });
  }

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
        var match = matchReleasePattern(link, assets);
        if (!match || !match.browser_download_url) return;
        link.href = match.browser_download_url;
        link.title = match.name + " (" + Math.round((match.size || 0) / 1048576) + " MB)";
        updated += 1;
      });
      torrentMarkers.forEach(function (link) {
        var match = matchReleasePattern(link, assets);
        if (!match) return;
        var torrent = assets.find(function (asset) {
          return asset.name === (match.name + ".torrent");
        });
        if (!torrent || !torrent.browser_download_url) return;
        link.href = torrent.browser_download_url;
        link.title = torrent.name + " (" + Math.max(1, Math.round((torrent.size || 0) / 1024)) + " KB)";
      });
      var manifestAsset = assets.find(function (asset) {
        return /^peeria-.*-release-torrents\.json$/.test(asset.name || "");
      });
      if (manifestAsset && manifestAsset.browser_download_url) {
        fetch(manifestAsset.browser_download_url, { cache: "no-store" })
          .then(function (res) { if (!res.ok) throw new Error("HTTP " + res.status); return res.json(); })
          .then(function (manifest) { renderTorrentManifest(manifest, assets); })
          .catch(function () { /* direct .torrent links and manifest link remain available */ });
      }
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
