(function () {
  "use strict";
  var status = document.getElementById("contact-copy-status");

  function announce(message) {
    if (status) status.textContent = message;
  }

  async function copyText(text) {
    if (navigator.clipboard && window.isSecureContext) {
      await navigator.clipboard.writeText(text);
      return true;
    }
    var input = document.createElement("textarea");
    input.value = text;
    input.setAttribute("readonly", "");
    input.style.position = "fixed";
    input.style.top = "0";
    input.style.left = "0";
    input.style.opacity = "0";
    document.body.appendChild(input);
    input.focus();
    input.select();
    var ok = false;
    try {
      ok = document.execCommand("copy");
    } catch (e) {
      ok = false;
    }
    document.body.removeChild(input);
    return ok;
  }

  var buttons = Array.prototype.slice.call(
    document.querySelectorAll("[data-copy-target]"));
  buttons.forEach(function (button) {
    button.addEventListener("click", async function () {
      var target = document.getElementById(button.getAttribute("data-copy-target"));
      if (!target) return;
      var text = (target.textContent || "").trim();
      var done = button.getAttribute("data-copy-done") || "Copied";
      try {
        var ok = await copyText(text);
        announce(ok ? done : "Copy failed — select and copy the value manually.");
      } catch (e) {
        announce("Copy failed — select and copy the value manually.");
      }
    });
  });
})();
