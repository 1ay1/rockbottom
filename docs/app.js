// The site works without this. It adds copy buttons, search (/), themes (t) and keys (?).
(() => {
  const base = "/rockbottom", root = document.documentElement;
  const $ = (s, at = document) => at.querySelector(s), $$ = (s, at = document) => [...at.querySelectorAll(s)];
  const make = (tag, props = {}, ...kids) => { const e = Object.assign(document.createElement(tag), props); e.append(...kids); return e; };
  const keep = (k, v) => { try { v == null ? localStorage.removeItem(k) : localStorage.setItem(k, v); } catch {} };
  const kept = (k) => { try { return localStorage.getItem(k); } catch { return null; } };

  // ── copying ──
  const copied = async (button, text) => {
    const was = button.textContent;
    try { await navigator.clipboard.writeText(text); button.textContent = "copied"; } catch { button.textContent = "couldn't copy"; }
    setTimeout(() => (button.textContent = was), 1400);
  };
  for (const box of $$(".code")) {
    if ($(".from", box)) continue;
    const button = make("button", { type: "button", className: "copy", textContent: "copy" });
    button.onclick = () => {
      const lines = $$(".cmd", box).map((c) => { const k = c.cloneNode(true); $$(".c", k).forEach((n) => n.remove()); return k.textContent.trimEnd(); });
      copied(button, lines.length ? lines.join("\n") : $("code", box).textContent);
    };
    box.append(button);
  }
  const whole = $("[data-copy-page]");
  if (whole) whole.onclick = async () => copied(whole, await (await fetch("index.md")).text());

  // the system you're on, chosen for you
  if (/Windows/.test(navigator.userAgent)) $$("[data-os=windows]").forEach((i) => (i.checked = true));
  const path = $("#path");
  if (path) path.textContent = location.pathname;

  // ── where you are on the page ──
  const marks = $$(".toc a").map((a) => [a, document.getElementById(decodeURIComponent(a.hash.slice(1)))]);
  if (marks.length) {
    const look = () => {
      let here = marks[0];
      for (const m of marks) if (m[1] && m[1].getBoundingClientRect().top < 140) here = m;
      if (innerHeight + scrollY >= document.body.scrollHeight - 4) here = marks.at(-1);
      marks.forEach((m) => m[0].classList.toggle("here", m === here));
    };
    addEventListener("scroll", look, { passive: true });
    look();
  }

  // ── a list you type into ──
  function picker({ className = "", label, hint, rows, onmove, onpick, onclose }) {
    const input = make("input", { type: "text", placeholder: label, autocomplete: "off", spellcheck: false });
    const list = make("ul", { role: "listbox", id: "found" });
    const box = make("dialog", { className }, input, list, make("p", { textContent: hint }));
    input.setAttribute("aria-label", label); input.setAttribute("role", "combobox"); input.setAttribute("aria-controls", "found"); input.setAttribute("aria-expanded", "true");
    document.body.append(box);
    let shown = [], at = 0;
    const point = (i, move = true) => {
      at = Math.max(0, Math.min(shown.length - 1, i));
      [...list.children].forEach((li, n) => { li.setAttribute("aria-selected", n === at); if (n === at) { li.scrollIntoView({ block: "nearest" }); input.setAttribute("aria-activedescendant", li.id); } });
      if (move && shown[at]) onmove?.(shown[at]);
    };
    const fill = (first) => {
      shown = rows(input.value.trim().toLowerCase());
      list.replaceChildren(...shown.map((r, n) => { const li = r.draw(); li.id = "found-" + n; li.setAttribute("role", "option"); li.onclick = (e) => { e.preventDefault(); point(n); pick(); }; return li; }));
      if (!shown.length) list.append(make("li", { textContent: "nothing by that name" }));
      point(first ? Math.max(0, shown.findIndex((r) => r.now)) : 0, !first);
    };
    let picked = false;
    const pick = () => { if (!shown[at]) return; picked = true; box.close(); onpick(shown[at]); };
    input.oninput = () => fill(false);
    box.onkeydown = (e) => {
      const step = { ArrowDown: 1, ArrowUp: -1, PageDown: 10, PageUp: -10 }[e.key];
      if (step) { e.preventDefault(); point(at + step); } else if (e.key === "Enter") { e.preventDefault(); pick(); }
      e.stopPropagation();
    };
    box.onclick = (e) => { if (e.target === box) box.close(); };
    box.onclose = () => { if (!picked) onclose?.(); box.remove(); };
    box.showModal(); fill(true); input.focus();
  }

  // ── search ──
  let index;
  async function search() {
    index ??= await (await fetch(base + "/search.json")).json();
    const lit = (text, words) => {
      const out = make("span"), low = text.toLowerCase();
      let i = 0;
      while (i < text.length) {
        const next = words.map((w) => [low.indexOf(w, i), w.length]).filter(([p]) => p >= 0).sort((a, b) => a[0] - b[0])[0];
        if (!next) break;
        out.append(text.slice(i, next[0]), make("mark", { textContent: text.slice(next[0], next[0] + next[1]) }));
        i = next[0] + next[1];
      }
      out.append(text.slice(i));
      return out;
    };
    picker({
      label: "search the docs", hint: "↑↓ choose · enter open · esc close",
      rows: (q) => {
        const words = q.split(/\s+/).filter(Boolean);
        const found = [];
        for (const [page, part, url, text] of index) {
          if (!words.length) { if (!part) found.push([0, page, part, url, text]); continue; }
          const title = (part || page).toLowerCase(), all = `${page} ${part} ${text}`.toLowerCase();
          if (!words.every((w) => all.includes(w))) continue;
          found.push([words.reduce((n, w) => n + (title.startsWith(w) ? 6 : title.includes(w) ? 4 : page.toLowerCase().includes(w) ? 2 : 1), part ? 0 : 0.5), page, part, url, text]);
        }
        return found.sort((a, b) => b[0] - a[0]).slice(0, 30).map(([, page, part, url, text]) => {
          const near = words.length ? Math.max(0, text.toLowerCase().indexOf(words[0]) - 24) : 0;
          return { url, draw: () => make("li", {}, make("a", { href: `${base}/${url}` }, lit(part ? `${page} › ${part}` : page, words)), make("small", {}, lit((near ? "…" : "") + text.slice(near, near + 120), words))) };
        });
      },
      onpick: (r) => (location.href = `${base}/${r.url.includes("#") ? r.url : r.url + "/"}`),
    });
  }

  // ── themes: rb's own ──
  let themes;
  const lum = (h) => [0, 2, 4].map((i) => parseInt(h.slice(i, i + 2), 16) / 255).map((v) => (v <= 0.03928 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4)).reduce((n, v, i) => n + v * [0.2126, 0.7152, 0.0722][i], 0);
  const mix = (a, b, p) => `color-mix(in srgb, ${a} ${p}%, ${b})`;
  const css = (s) => Object.entries({
    bg: s.background, soft: s.surface, elev: mix(s.surface, s.text, 92), rule: s.border, hair: mix(s.border, s.background, 55), text: s.text, dim: mix(s.text, s.background, 84), faint: mix(s.text, s.background, 62),
    accent: s.accent, head: s.info, path: s.info, cmd: s.secondary, env: s.warning, val: mix(s.error, s.warning, 60), calm: s.success, busy: s.primary, stressed: mix(s.error, s.warning, 50), critical: s.error,
  }).map(([k, v]) => `--${k}:${v}`).join(";");
  function wear(t, remember) {
    root.style.cssText = t.css ?? "";
    if (t.mode) root.dataset.theme = t.mode; else delete root.dataset.theme;
    if (remember) { keep("rb-theme", t.mode); keep("rb-css", t.css); keep("rb-name", t.name); }
  }
  async function pickTheme() {
    if (!themes) {
      const json = await (await fetch(base + "/themes.json")).json();
      const own = [{ name: "Match the system" }, { name: "Dark", mode: "dark" }, { name: "Light", mode: "light" }];
      themes = own.concat(json.themes.map(([name, ...hex]) => {
        const s = Object.fromEntries(json.slots.map((k, i) => [k, "#" + hex[i]]));
        return { name, mode: lum(hex[0]) > 0.4 ? "light" : "dark", css: css(s), tones: [s.background, s.accent, s.primary, s.secondary, s.warning, s.error] };
      }));
    }
    const before = { css: root.style.cssText, mode: root.dataset.theme }, now = kept("rb-name") ?? "Match the system";
    picker({
      className: "beside", label: `${themes.length - 3} themes, the ones rb has`, hint: "↑↓ try · enter keep · esc go back",
      rows: (q) => themes.filter((t) => t.name.toLowerCase().includes(q)).map((t) => ({
        ...t, now: t.name === now,
        draw: () => { const li = make("li", { textContent: t.name }); if (t.tones) li.prepend(make("span", { className: "tones" }, ...t.tones.map((c) => { const i = make("i"); i.style.background = c; return i; }))); return li; },
      })),
      onmove: (t) => wear(t, false), onpick: (t) => wear(t, true), onclose: () => wear(before, false),
    });
  }

  // ── keys ──
  function help() {
    const box = make("dialog", {}, make("dl")), dl = $("dl", box);
    for (const [k, does] of [["/", "search"], ["t", "themes"], ["j k", "scroll"], ["g G", "top, bottom"], ["[ ]", "previous, next page"], ["h", "home"], ["d", "docs"], ["?", "this"]]) dl.append(make("dt", {}, ...k.split(" ").flatMap((c, i) => [i ? " " : "", make("kbd", { textContent: c })])), make("dd", { textContent: does }));
    document.body.append(box);
    box.onclick = (e) => { if (e.target === box) box.close(); };
    box.onclose = () => box.remove();
    box.showModal();
  }
  const open = { search, themes: pickTheme };
  $$("[data-open]").forEach((b) => (b.onclick = () => open[b.dataset.open]()));
  const follow = (s) => { const a = $(s); if (a) location.href = a.href; };
  addEventListener("keydown", (e) => {
    if ((e.ctrlKey || e.metaKey) && e.key === "k") { e.preventDefault(); if (!$("dialog[open]")) search(); return; }
    if (e.ctrlKey || e.metaKey || e.altKey || $("dialog[open]") || /^(INPUT|TEXTAREA|SELECT)$/.test(e.target.tagName) && e.target.type !== "radio") return;
    const act = {
      "/": search, t: pickTheme, "?": help, j: () => scrollBy(0, 69), k: () => scrollBy(0, -69), g: () => scrollTo(0, 0), G: () => scrollTo(0, document.body.scrollHeight),
      "[": () => follow("a[rel=prev]"), "]": () => follow("a[rel=next]"), h: () => (location.href = base + "/"), d: () => (location.href = base + "/docs/"),
    }[e.key];
    if (act) { e.preventDefault(); act(); }
  });
})();
