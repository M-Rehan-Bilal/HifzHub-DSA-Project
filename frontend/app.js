"use strict";

/* ==========================================================================
   HifzHub · student app
   Talks to the C++ backend. Every request carries the session token, and
   every server message is shown to the student.
   ========================================================================== */

/* ---------- Configuration ---------- */
const API = (document.querySelector('meta[name="hifzhub-api"]')?.content ?? "").replace(/\/$/, "");
const SESSION_KEY = "hifzhub-session";
const TEXT_SCALE_KEY = "hifzhub-text-scale";
const TEXT_SCALES = [0.9, 1, 1.12, 1.25];
const MAX_USERNAME_BYTES = 23;
const MIN_PASSWORD_BYTES = 8;
const MAX_PASSWORD_BYTES = 128;
const MAX_ANSWER_BYTES = 128;
const MAX_SEARCH_CHARS = 64;
const PANELS = ["revise", "surahs", "progress", "leaderboard", "snapshots"];
const EVENT_LABELS = {
  memorize: "Memorized",
  quiz_pass: "Revision passed",
  quiz_fail: "Revision failed",
  undo: "Undo",
  reset: "Surah reset",
  restore: "Snapshot restored",
};
const HISTORY_EVENTS = { 1: "memorize", 2: "quiz_pass", 3: "quiz_fail", 4: "undo", 5: "reset", 6: "restore" };
const STATUS_ICONS = { Memorized: "✓", Forgotten: "✕", "Not Memorized": "○" };

const reduceMotion = window.matchMedia("(prefers-reduced-motion: reduce)").matches;
const encoder = new TextEncoder();
const bytes = text => encoder.encode(text).length;
const dateFmt = new Intl.DateTimeFormat(undefined, { dateStyle: "medium", timeStyle: "short" });
const rtf = new Intl.RelativeTimeFormat(undefined, { numeric: "auto" });

/* ---------- DOM shortcuts ---------- */
const $ = id => document.getElementById(id);
const $$ = selector => document.querySelectorAll(selector);

const authView = $("auth-view");
const appView = $("app-view");
const authForm = $("auth-form");
const usernameInput = $("username");
const passwordInput = $("password");
const usernameHint = $("username-hint");
const passwordHint = $("password-hint");
const authSubmit = $("auth-submit");
const authMessage = $("auth-message");
const appMessage = $("app-message");
const quizForm = $("quiz-form");
const quizInput = $("quiz-answer");
const quizMessage = $("quiz-message");
const searchInput = $("surah-search");
const searchWrap = searchInput.closest(".search-wrap");
const historyMessage = $("history-message");

/* ---------- State ---------- */
const state = {
  session: null,              // { username, token, studentId, isAdmin }
  tab: null,                  // the tab on screen
  surahs: [],                 // every Surah, in name order (from the BST)
  ayahInfo: new Map(),        // ayah id -> { surahName, surah, ayah } (from /syllabus)
  surah: null,                // Surah open in the Surahs tab: { number, name }
  sort: "number",
  quiz: null,                 // { id, surah, ayahNumber } of the open quiz
  lastAyahId: 0,              // starting point for "Find nearest gap"
};
let authMode = "login";
let scaleIndex = 1;
let searchSeq = 0;
let searchTimer;
let availabilityTimer;

/* ==========================================================================
   Helpers
   ========================================================================== */

// Builds an element without innerHTML, so server text is never parsed as markup.
function h(tag, props = {}, ...children) {
  const node = document.createElement(tag);
  for (const [key, value] of Object.entries(props)) {
    if (value === undefined || value === null || value === false) continue;
    if (key === "text") node.textContent = value;
    else if (key === "dataset") Object.assign(node.dataset, value);
    else if (key.startsWith("on")) node.addEventListener(key.slice(2), value);
    else node.setAttribute(key, value === true ? "" : String(value));
  }
  for (const child of children.flat()) {
    if (child === undefined || child === null || child === false) continue;
    node.append(child instanceof Node ? child : String(child));
  }
  return node;
}

function setNotice(node, text = "", kind = "") {
  node.textContent = text;
  node.className = kind ? `notice ${kind}` : "notice";
}

class ApiError extends Error {
  constructor(message, status) {
    super(message);
    this.status = status;
  }
}

async function api(path, { method = "GET", token, json, form, query } = {}) {
  const url = new URL(API + path, window.location.href);
  for (const [key, value] of Object.entries(query ?? {})) {
    if (value !== undefined && value !== null && value !== "") url.searchParams.set(key, value);
  }

  const headers = {};
  let body;
  if (token) headers.Authorization = `Bearer ${token}`;
  if (json !== undefined) {
    headers["Content-Type"] = "application/json";
    body = JSON.stringify(json);
  } else if (form) {
    headers["Content-Type"] = "application/x-www-form-urlencoded";
    body = new URLSearchParams(form).toString();
  }

  let response;
  try {
    response = await fetch(url, { method, headers, body, cache: "no-store" });
  } catch {
    throw new ApiError("Cannot reach the HifzHub server. Check your connection and try again.", 0);
  }
  const data = await response.json().catch(() => ({}));
  if (!response.ok) throw new ApiError(data.error || `Request failed (${response.status}).`, response.status);
  return data;
}

// Runs an action, disables its control while it runs, and reports any error.
async function run(control, action, target = appMessage) {
  if (control) {
    control.disabled = true;
    control.setAttribute("aria-busy", "true");
  }
  try {
    return await action();
  } catch (error) {
    fail(error, target);
    return undefined;
  } finally {
    if (control) {
      control.disabled = false;
      control.removeAttribute("aria-busy");
    }
  }
}

function fail(error, target = appMessage) {
  if (error instanceof ApiError && error.status === 401 && state.session) {
    endSession("Your session has ended. Please log in again.", "error");
    return;
  }
  setNotice(target, error.message || "Something went wrong. Please try again.", "error");
}

const dateTime = ms => dateFmt.format(ms);

function relativeFromNow(ms) {
  const diff = ms - Date.now();
  const units = [["day", 86_400_000], ["hour", 3_600_000], ["minute", 60_000]];
  for (const [unit, size] of units) {
    if (Math.abs(diff) >= size) return rtf.format(Math.round(diff / size), unit);
  }
  return "now";
}

const statusKey = status => status.toLowerCase().replace(/\s+/g, "-");

function statusBadge(status) {
  return h("span", { class: `badge badge-${statusKey(status)}` },
    h("span", { "aria-hidden": "true" }, STATUS_ICONS[status] ?? "○"),
    status);
}

function dueText(ayah) {
  if (ayah.status === "Memorized") {
    if (!ayah.due_minutes) return "Scheduled";
    const ms = ayah.due_minutes * 60_000;
    return ms - Date.now() < 60_000
      ? `Due now · ${dateTime(ms)}`
      : `Next revision ${relativeFromNow(ms)} · ${dateTime(ms)}`;
  }
  return ayah.status === "Forgotten" ? "Forgotten · memorize again to restart" : "Not started";
}

function ayahName(id) {
  const info = state.ayahInfo.get(id);
  return info ? `${info.surahName}, ayah ${info.ayah}` : `Ayah ${id}`;
}

function surahName(number) {
  return state.surahs.find(surah => surah.number === number)?.name ?? `Surah ${number}`;
}

// Shows the blank as "____" in gold, so the masked text reads like a fill-in.
function renderMasked(container, text) {
  const parts = text.split("____");
  const nodes = [];
  parts.forEach((part, index) => {
    if (index > 0) nodes.push(h("span", { class: "blank" }, "____"));
    nodes.push(part);
  });
  container.replaceChildren(...nodes);
}

function askConfirm({ title, text, label = "Confirm", danger = false }) {
  const dialog = $("confirm-dialog");
  const ok = $("confirm-ok");
  $("confirm-title").textContent = title;
  $("confirm-text").textContent = text;
  ok.textContent = label;
  ok.className = danger ? "btn btn-danger" : "btn btn-primary";
  dialog.returnValue = "";
  return new Promise(resolve => {
    dialog.addEventListener("close", () => resolve(dialog.returnValue === "ok"), { once: true });
    dialog.showModal();
  });
}

/* ==========================================================================
   Sign in and sign up
   ========================================================================== */

function setAuthMode(mode) {
  authMode = mode;
  const login = mode === "login";
  $("login-tab").classList.toggle("is-active", login);
  $("signup-tab").classList.toggle("is-active", !login);
  $("login-tab").setAttribute("aria-pressed", String(login));
  $("signup-tab").setAttribute("aria-pressed", String(!login));
  authSubmit.textContent = login ? "Log in" : "Create account";
  passwordInput.autocomplete = login ? "current-password" : "new-password";
  passwordHint.textContent = login ? "" : `At least ${MIN_PASSWORD_BYTES} characters.`;
  usernameHint.textContent = "";
  usernameHint.className = "hint";
  setNotice(authMessage);
}

function checkCredentials(username, password) {
  if (!username) return "Enter a username.";
  if (bytes(username) > MAX_USERNAME_BYTES) return `Usernames can be up to ${MAX_USERNAME_BYTES} bytes long.`;
  if (!password) return "Enter your password.";
  const size = bytes(password);
  if (size > MAX_PASSWORD_BYTES) return `Passwords can be up to ${MAX_PASSWORD_BYTES} bytes long.`;
  if (authMode === "signup" && size < MIN_PASSWORD_BYTES) {
    return `Passwords need at least ${MIN_PASSWORD_BYTES} characters.`;
  }
  return "";
}

// Checks username availability while signing up. Results that arrive late are ignored.
usernameInput.addEventListener("input", () => {
  clearTimeout(availabilityTimer);
  usernameHint.textContent = "";
  usernameHint.className = "hint";
  const name = usernameInput.value.trim();
  if (authMode !== "signup" || !name || bytes(name) > MAX_USERNAME_BYTES) return;

  availabilityTimer = setTimeout(async () => {
    try {
      const { available } = await api("/users/check", { query: { name } });
      if (usernameInput.value.trim() !== name) return;
      usernameHint.textContent = available ? "Available." : "That username is taken.";
      usernameHint.className = available ? "hint ok" : "hint danger";
    } catch {
      // The hint is optional, so a failed check stays silent.
    }
  }, 400);
});

$("login-tab").addEventListener("click", () => setAuthMode("login"));
$("signup-tab").addEventListener("click", () => setAuthMode("signup"));

authForm.addEventListener("submit", async event => {
  event.preventDefault();
  const username = usernameInput.value.trim();
  const password = passwordInput.value;
  const problem = checkCredentials(username, password);
  if (problem) {
    setNotice(authMessage, problem, "error");
    return;
  }

  await run(authSubmit, async () => {
    setNotice(authMessage, authMode === "login" ? "Logging you in…" : "Creating your account…");
    const path = authMode === "login" ? "/login" : "/signup";
    const data = await api(path, { method: "POST", json: { username, password } });
    passwordInput.value = "";
    setNotice(authMessage);
    await startSession({
      username,
      token: data.token,
      studentId: data.student_id,
      isAdmin: Boolean(data.is_admin),
    });
  }, authMessage);
});

/* ==========================================================================
   Session
   ========================================================================== */

function readSavedSession() {
  try {
    const saved = JSON.parse(sessionStorage.getItem(SESSION_KEY));
    return saved?.username && saved?.token ? saved : null;
  } catch {
    return null;
  }
}

async function startSession(session) {
  state.session = session;
  sessionStorage.setItem(SESSION_KEY, JSON.stringify(session));
  $("whoami").textContent = session.username;
  document.querySelector(".account-avatar").textContent = session.username.slice(0, 1).toUpperCase();
  $("admin-link").classList.toggle("hidden", !session.isAdmin);
  authView.classList.add("hidden");
  appView.classList.remove("hidden");

  await run(null, async () => {
    await loadSyllabus();
    if (!state.surahs.length) {
      const { surahs } = await api("/surahs/search");
      state.surahs = surahs;
    }
  });

  showTab(location.hash.slice(1) || "revise");
}

function endSession(message = "", kind = "") {
  state.session = null;
  state.quiz = null;
  state.surah = null;
  state.tab = null;
  state.lastAyahId = 0;
  sessionStorage.removeItem(SESSION_KEY);
  clearPanels();
  appView.classList.add("hidden");
  authView.classList.remove("hidden");
  authForm.reset();
  setAuthMode("login");
  setNotice(authMessage, message, kind);
}

// Empties every panel so the next student never sees the previous student's data.
function clearPanels() {
  for (const id of ["stat-memorized", "stat-forgotten", "stat-not", "stat-points", "stat-accuracy", "stat-attempts"]) {
    $(id).textContent = "–";
  }
  for (const id of ["recent-list", "history-list", "leaderboard-list", "snapshot-list", "ayah-list", "surah-grid"]) {
    $(id).replaceChildren();
  }
  $("surah-detail").hidden = true;
  $("journey-progress").value = 0;
  $("journey-percent").textContent = "—";
  $("journey-copy").textContent = "Loading your progress…";
  $("nearest-result").hidden = true;
  $("from-input").value = "";
  $("to-input").value = "";
  searchInput.value = "";
  syncSearch();
  closeQuiz();
  setNotice(quizMessage);
  setNotice(appMessage);
  setNotice(historyMessage);
}

$("logout-btn").addEventListener("click", () => {
  const token = state.session?.token;
  endSession("You have logged out.");
  if (token) api("/logout", { method: "POST", token }).catch(() => { });
});

/* ==========================================================================
   Navigation and text size
   ========================================================================== */

function showTab(name, { focusHeading = false } = {}) {
  if (!state.session) return;
  const tab = PANELS.includes(name) ? name : "revise";
  const changed = state.tab !== tab;
  state.tab = tab;
  $("student-section-name").textContent = ({ revise: "Revise", surahs: "Surahs", progress: "Progress", leaderboard: "Leaderboard", snapshots: "Backups" })[tab];
  if (changed) window.scrollTo({ top: 0, behavior: "auto" });

  for (const panel of $$(".panel")) {
    panel.classList.toggle("hidden", panel.dataset.panel !== tab);
  }
  for (const button of $$(".tabs .tab")) {
    const current = button.dataset.tab === tab;
    button.classList.toggle("is-active", current);
    if (current) button.setAttribute("aria-current", "page");
    else button.removeAttribute("aria-current");
  }
  if (location.hash !== `#${tab}`) history.replaceState(null, "", `#${tab}`);

  // A message from the previous tab should not follow the student here
  if (changed) setNotice(appMessage);

  if (focusHeading) {
    document.querySelector(`[data-panel="${tab}"] h2`)?.focus({ preventScroll: true });
  }
  if (changed) loadTab(tab);
}

function loadTab(tab) {
  const loaders = {
    revise: refreshProgress,
    surahs: async () => {
      await loadSurahList(searchInput.value);
      if (state.surah) await refreshSurah();
    },
    progress: async () => {
      await refreshProgress();
      await loadHistory();
    },
    leaderboard: loadLeaderboard,
    snapshots: loadSnapshots,
  };
  if (state.session) run(null, loaders[tab]);
}

$$(".tabs .tab").forEach(button => {
  button.addEventListener("click", () => showTab(button.dataset.tab, { focusHeading: true }));
});

window.addEventListener("hashchange", () => showTab(location.hash.slice(1)));

/* ---------- "/" shortcut ----------
   On Surahs: focus the search field where it is, with no page jump.
   On any other tab: open Surahs first, then focus the field. */
function focusSearch() {
  showTab("surahs");
  searchInput.scrollIntoView({ block: "center", behavior: reduceMotion ? "auto" : "smooth" });
  searchInput.focus({ preventScroll: true });
  searchInput.select();

  // A short pulse shows the student where the cursor went
  searchWrap.classList.remove("flash");
  void searchWrap.offsetWidth; // restart the animation
  searchWrap.classList.add("flash");
  searchWrap.addEventListener("animationend", () => searchWrap.classList.remove("flash"), { once: true });
}

document.addEventListener("keydown", event => {
  if (event.key !== "/" || event.ctrlKey || event.metaKey || event.altKey) return;
  if (!state.session || $("confirm-dialog").open) return;

  // Leave "/" alone while the student is typing somewhere else
  const el = document.activeElement;
  if (el && (el.isContentEditable || ["INPUT", "TEXTAREA", "SELECT"].includes(el.tagName))) return;

  event.preventDefault();
  focusSearch();
});

function applyScale(index) {
  scaleIndex = Math.min(TEXT_SCALES.length - 1, Math.max(0, index));
  document.documentElement.style.setProperty("--scale", TEXT_SCALES[scaleIndex]);
  localStorage.setItem(TEXT_SCALE_KEY, String(scaleIndex));
}

$("font-down").addEventListener("click", () => applyScale(scaleIndex - 1));
$("font-up").addEventListener("click", () => applyScale(scaleIndex + 1));

/* ==========================================================================
   Data loading
   ========================================================================== */

// Built once from the public syllabus. Maps each ayah id to its Surah and number.
async function loadSyllabus() {
  if (state.ayahInfo.size) return;
  const root = await api("/syllabus");
  for (const surah of root.children ?? []) {
    for (const ayah of surah.children ?? []) {
      state.ayahInfo.set(ayah.id, { surahName: surah.name, surah: surah.number, ayah: ayah.number });
    }
  }
}

async function refreshProgress() {
  const data = await api("/progress", { token: state.session.token });
  $("stat-memorized").textContent = data.memorized;
  $("stat-forgotten").textContent = data.forgotten;
  $("stat-not").textContent = data.not_memorized;
  $("stat-points").textContent = data.points;
  const count = Math.max(0, Math.min(564, Number(data.memorized) || 0));
  $("journey-progress").value = count;
  $("journey-percent").textContent = `${(count / 564 * 100).toFixed(1)}%`;
  $("journey-copy").textContent = `${count} of 564 ayat memorized`;
  renderEvents($("recent-list"), data.recent_events, "No activity yet.");
}

async function refreshAll() {
  await refreshProgress();
  if (state.surah) await refreshSurah();
}

/* ==========================================================================
   Revise tab
   ========================================================================== */

function closeQuiz() {
  state.quiz = null;
  quizForm.hidden = true;
  quizInput.value = "";
}

$("next-revision-btn").addEventListener("click", event => run(event.currentTarget, async () => {
  const { revision, message } = await api("/revisions/next", { token: state.session.token });
  closeQuiz();
  if (!revision) {
    setNotice(quizMessage, message || "No revisions due right now.");
    return;
  }
  state.quiz = { id: revision.id, surah: revision.surah, ayahNumber: revision.ayah_number };
  renderMasked($("quiz-text"), revision.masked_text);
  quizForm.hidden = false;
  setNotice(quizMessage, `${surahName(revision.surah)}, ayah ${revision.ayah_number}. Type the hidden word.`);
  quizInput.focus();
}, quizMessage));

quizForm.addEventListener("submit", event => {
  event.preventDefault();
  const quiz = state.quiz;
  const answer = quizInput.value.trim();
  if (!quiz) {
    setNotice(quizMessage, "Get a revision first.", "error");
    return;
  }
  if (!answer) {
    setNotice(quizMessage, "Type the missing word first.", "error");
    return;
  }
  if (bytes(answer) > MAX_ANSWER_BYTES) {
    setNotice(quizMessage, "That answer is too long.", "error");
    return;
  }

  run(event.submitter, async () => {
    try {
      const result = await api(`/revisions/${quiz.id}/answer`, {
        method: "POST",
        token: state.session.token,
        form: { answer },
      });
      closeQuiz();
      setNotice(
        quizMessage,
        `${result.message} ${result.submissions_left} quiz answers left in this window.`,
        result.correct ? "success" : "error",
      );
      await refreshAll();
    } catch (error) {
      if (error.status === 409) closeQuiz();
      throw error;
    }
  }, quizMessage);
});

$("undo-btn").addEventListener("click", event => run(event.currentTarget, async () => {
  await api("/undo", { method: "POST", token: state.session.token });
  setNotice(appMessage, "Last change undone.", "success");
  await refreshAll();
}));

$("nearest-btn").addEventListener("click", event => run(event.currentTarget, async () => {
  const result = await api("/ayahs/nearest", {
    token: state.session.token,
    query: { from: state.lastAyahId },
  });
  state.lastAyahId = result.id;

  const target = { number: result.surah, name: surahName(result.surah) };
  const box = $("nearest-result");
  box.hidden = false;
  box.replaceChildren(
    h("p", {}, `Nearest gap: ${target.name}, ayah ${result.ayah} · ${result.status}`),
    h("div", { class: "btn-row" },
      h("button", {
        class: "btn btn-ghost btn-sm",
        type: "button",
        onclick: () => run(null, async () => {
          showTab("surahs");
          await openSurah(target);
          focusAyah(result.id);
        }),
      }, "Open Surah")),
  );
}));

/* ==========================================================================
   Surahs tab
   ========================================================================== */

const normalizeName = text => text.toLowerCase().replace(/[^a-z]/g, "");

// Uses the server's prefix search first. If that finds nothing, it falls back to a
// match anywhere in the name, so "falaq" still finds Al-Falaq.
async function findSurahs(text) {
  const query = text.trim().slice(0, MAX_SEARCH_CHARS);
  if (!query) return state.surahs;
  const { surahs } = await api("/surahs/search", { query: { name: query } });
  if (surahs.length) return surahs;
  const needle = normalizeName(query);
  if (!needle) return [];
  return state.surahs.filter(surah => normalizeName(surah.name).includes(needle));
}

async function loadSurahList(text = "") {
  const seq = ++searchSeq;
  const surahs = await findSurahs(text);
  if (seq !== searchSeq) return; // a newer search has started
  renderSurahGrid(surahs);
}

function renderSurahGrid(surahs) {
  $("surah-empty").hidden = surahs.length > 0;
  $("surah-grid").replaceChildren(...surahs.map(surah => h("button", {
    type: "button",
    class: "surah-chip",
    dataset: { number: surah.number },
    "aria-pressed": String(state.surah?.number === surah.number),
    onclick: () => run(null, () => openSurah(surah)),
  },
    h("span", { class: "chip-num" }, surah.number),
    h("span", { class: "chip-name" }, surah.name))));
}

// Shows or hides the clear button and the "/" badge to match the field
function syncSearch() {
  searchWrap.classList.toggle("has-value", Boolean(searchInput.value));
}

function clearSearch() {
  searchInput.value = "";
  syncSearch();
  clearTimeout(searchTimer);
  run(null, () => loadSurahList(""));
  searchInput.focus();
}

searchInput.addEventListener("input", () => {
  syncSearch();
  const value = searchInput.value;
  clearTimeout(searchTimer);
  searchTimer = setTimeout(() => run(null, () => loadSurahList(value)), 180);
});

searchInput.addEventListener("keydown", event => {
  if (event.key === "Escape" && searchInput.value) {
    event.preventDefault();
    clearSearch();
  }
});

$("search-clear").addEventListener("click", clearSearch);

async function openSurah(surah) {
  state.surah = surah;
  for (const chip of $$(".surah-chip")) {
    chip.setAttribute("aria-pressed", String(Number(chip.dataset.number) === surah.number));
  }
  $("surah-detail").hidden = false;
  $("surah-heading").textContent = surah.name;
  $("surah-meta").textContent = `Surah ${surah.number}`;
  await refreshSurah();
  $("surah-heading").focus({ preventScroll: true });
  $("surah-detail").scrollIntoView({ behavior: reduceMotion ? "auto" : "smooth", block: "start" });
}

async function refreshSurah() {
  const surah = state.surah;
  if (!surah) return;
  const token = state.session.token;
  const [mastery, list] = await Promise.all([
    api(`/surahs/${surah.number}/mastery`, { token }),
    api(`/surahs/${surah.number}/ayahs`, { token, query: { sort: state.sort } }),
  ]);
  if (state.surah?.number !== surah.number) return; // the student moved on

  $("mastery-percent").textContent = `${mastery.percent}%`;
  $("mastery-fill").style.width = `${mastery.percent}%`;
  $("mastery-count").textContent = `${mastery.memorized} of ${mastery.total} ayat memorized`;
  renderAyahs(list.ayahs);
}

$("sort-select").addEventListener("change", event => {
  state.sort = event.target.value;
  run(null, refreshSurah);
});

$("reset-surah-btn").addEventListener("click", async event => {
  const surah = state.surah;
  if (!surah) return;
  const confirmed = await askConfirm({
    title: `Reset ${surah.name}?`,
    text: "Every ayah in this Surah goes back to Not Memorized. The history log keeps the record.",
    label: "Reset Surah",
    danger: true,
  });
  if (!confirmed) return;

  await run(event.currentTarget, async () => {
    const result = await api(`/surahs/${surah.number}/reset`, { method: "POST", token: state.session.token });
    setNotice(appMessage, `Reset ${result.reset} ayat in ${surah.name}.`, "success");
    await refreshAll();
  });
});

function renderAyahs(ayahs) {
  const list = $("ayah-list");
  if (!ayahs.length) {
    list.replaceChildren(h("p", { class: "muted" }, "No ayat found."));
    return;
  }
  list.replaceChildren(...ayahs.map(ayahCard));
}

function ayahCard(ayah) {
  const memorized = ayah.status === "Memorized";
  const card = h("article", {
    class: "ayah",
    tabindex: "0",
    dataset: { ayah: ayah.id, status: statusKey(ayah.status) },
    "aria-labelledby": `ayah-title-${ayah.id}`,
  },
    h("div", { class: "ayah-head" },
      h("h3", { id: `ayah-title-${ayah.id}`, class: "ayah-title" }, `Ayah ${ayah.ayah_number}`),
      statusBadge(ayah.status)),
    h("p", { class: "quran ayah-text", lang: "ar", dir: "rtl" }, ayah.text),
    h("div", { class: "ayah-foot" },
      h("span", { class: "muted small" }, dueText(ayah)),
      memorized ? null : h("button", {
        class: "btn btn-primary btn-sm",
        type: "button",
        "aria-label": `Mark ayah ${ayah.ayah_number} as memorized`,
        onclick: event => markMemorized(ayah, event.currentTarget),
      }, ayah.status === "Forgotten" ? "Memorize again" : "Mark as Memorized")));

  card.addEventListener("focus", () => { state.lastAyahId = ayah.id; });
  if (!memorized) {
    card.addEventListener("keydown", event => {
      if (event.key === "Enter" && event.target === card) {
        event.preventDefault();
        markMemorized(ayah, card.querySelector("button"));
      }
    });
  }
  return card;
}

async function markMemorized(ayah, control) {
  await run(control, async () => {
    const result = await api(`/ayahs/${ayah.id}/memorize`, { method: "POST", token: state.session.token });
    state.lastAyahId = ayah.id;
    setNotice(
      appMessage,
      `Ayah ${ayah.ayah_number} is memorized. Next revision ${relativeFromNow(result.due_minutes * 60_000)}.`,
      "success",
    );
    await refreshAll();
    focusAyah(ayah.id);
  });
}

function focusAyah(id) {
  document.querySelector(`.ayah[data-ayah="${id}"]`)?.focus();
}

/* ==========================================================================
   Progress tab
   ========================================================================== */

const normalizeHistory = record => ({
  event: HISTORY_EVENTS[record.event_type],
  success: record.result === 1,
  time: record.timestamp,
  ayah_id: record.ayah_id,
});

// Converts a datetime-local value to whole seconds. Empty or invalid input is undefined.
function toSeconds(value) {
  if (!value) return undefined;
  const ms = new Date(value).getTime();
  return Number.isNaN(ms) ? undefined : Math.floor(ms / 1000);
}

async function loadHistory() {
  const fromValue = $("from-input").value;
  const toValue = $("to-input").value;
  const from = toSeconds(fromValue);
  const to = toSeconds(toValue);

  if (from !== undefined && to !== undefined && from > to) {
    setNotice(historyMessage, "The start is after the end. Change one of the dates and try again.", "error");
    return;
  }

  const { history } = await api("/history", { token: state.session.token, query: { from, to } });
  const events = history.map(normalizeHistory).reverse(); // newest first

  const passes = events.filter(event => event.event === "quiz_pass").length;
  const fails = events.filter(event => event.event === "quiz_fail").length;
  const attempts = passes + fails;
  $("stat-accuracy").textContent = attempts ? `${Math.round((passes / attempts) * 100)}%` : "–";
  $("stat-attempts").textContent = attempts;

  const count = events.length;
  const summary = `${count} ${count === 1 ? "event" : "events"} ${fromValue || toValue ? "in this period" : "in total"}.`;
  setNotice(historyMessage, summary);

  renderEvents($("history-list"), events.slice(0, 200), "No activity in this period.");
}

$("history-form").addEventListener("submit", event => {
  event.preventDefault();
  run(event.submitter, loadHistory, historyMessage);
});

$("clear-range").addEventListener("click", () => {
  $("from-input").value = "";
  $("to-input").value = "";
  run(null, loadHistory, historyMessage);
});

function eventTone(event) {
  if (event === "quiz_pass") return "ok";
  if (event === "quiz_fail") return "fail";
  return "";
}

function renderEvents(list, events, emptyText) {
  list.replaceChildren(...(events.length
    ? events.map(event => h("li", { class: `event ${eventTone(event.event)}`.trim() },
      h("span", {}, `${EVENT_LABELS[event.event] ?? event.event} · ${ayahName(event.ayah_id)}`),
      h("time", { class: "muted small", datetime: new Date(event.time * 1000).toISOString() },
        dateTime(event.time * 1000))))
    : [h("li", { class: "muted" }, emptyText)]));
}

/* ==========================================================================
   Leaderboard tab
   ========================================================================== */

async function loadLeaderboard() {
  const { leaders } = await api("/leaderboard", { token: state.session.token });
  const me = state.session.username;
  $("leaderboard-list").replaceChildren(...(leaders.length
    ? leaders.map(row => h("li", { class: row.username === me ? "lb-row me" : "lb-row" },
      h("span", { class: "lb-rank" }, `#${row.rank}`),
      h("span", {}, row.username, row.username === me ? h("span", { class: "you-tag" }, "You") : null),
      h("span", { class: "lb-points" }, `${row.points} pts`)))
    : [h("li", { class: "muted" }, "No points yet.")]));
}

/* ==========================================================================
   Backups tab
   The snapshot routes are part of the spec. If the server does not offer them
   yet, the tab says so instead of failing.
   ========================================================================== */

async function loadSnapshots() {
  try {
    const { snapshots = [] } = await api("/snapshots", { token: state.session.token });
    $("snapshot-btn").disabled = false;
    $("snapshot-list").replaceChildren(...(snapshots.length
      ? snapshots.map(snapshotItem)
      : [h("li", { class: "muted" }, "No backups yet.")]));
  } catch (error) {
    if (error.status !== 404) throw error;
    $("snapshot-btn").disabled = true;
    $("snapshot-list").replaceChildren(h("li", { class: "muted" }, "Backups are not available on this server yet."));
  }
}

function snapshotItem(snapshot) {
  const id = snapshot.snapshot_id ?? snapshot.id;
  const time = snapshot.timestamp ?? snapshot.time;
  const label = time ? `Saved ${dateTime(time * 1000)}` : `Backup ${id}`;
  return h("li", { class: "event" },
    h("span", {}, label),
    h("button", {
      class: "btn btn-ghost btn-sm",
      type: "button",
      "aria-label": `Restore ${label}`,
      onclick: event => restoreSnapshot(id, event.currentTarget),
    }, "Restore"));
}

$("snapshot-btn").addEventListener("click", event => run(event.currentTarget, async () => {
  await api("/snapshots", { method: "POST", token: state.session.token });
  setNotice(appMessage, "Backup saved.", "success");
  await loadSnapshots();
}));

async function restoreSnapshot(id, control) {
  const confirmed = await askConfirm({
    title: "Restore this backup?",
    text: "Your current progress is replaced by the saved copy. The restore is recorded in your history.",
    label: "Restore",
    danger: true,
  });
  if (!confirmed) return;

  await run(control, async () => {
    await api(`/snapshots/${id}/restore`, { method: "POST", token: state.session.token });
    setNotice(appMessage, "Backup restored.", "success");
    await refreshAll();
  });
}

/* ==========================================================================
   Start-up
   ========================================================================== */

applyScale(Number(localStorage.getItem(TEXT_SCALE_KEY)) || 1);
setAuthMode("login");

const savedSession = readSavedSession();
if (savedSession) startSession(savedSession);