"use strict";

/* ==========================================================================
   HifzHub · student app
   Talks to the C++ backend. Every request carries the session token, and
   every server message is shown to the student.
   ========================================================================== */

/* ---------- Configuration ---------- */
const API = (document.querySelector('meta[name="hifzhub-api"]')?.content ?? "").replace(/\/$/, "");
const SESSION_KEY = "hifzhub-session";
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
let searchSeq = 0;
let searchTimer;
let availabilityTimer;
let quizOperation = null;
let memorizationOperation = null;
let undoPreview = null, undoStatus = "loading", undoSeq = 0;
let undoController = null, undoTimer = null;
let gapGeneration = 0;
let progressSeq = 0, readinessGeneration = 0, readinessTimer = null, readinessController = null;
const READINESS_REFRESH_MS = 10000;
let historySeq = 0, surahSeq = 0;
const LEADERBOARD_REFRESH_MS = 3000;
const LEADERBOARD_MAX_RETRY_MS = 30000;
let leaderboardTimer = null;
let leaderboardController = null;
let leaderboardGeneration = 0;
let leaderboardSignature = null;
let leaderboardRetry = LEADERBOARD_REFRESH_MS;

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

async function api(path, { method = "GET", token, json, form, query, signal } = {}) {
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
    response = await fetch(url, { method, headers, body, cache: "no-store", signal });
  } catch {
    throw new ApiError("Cannot reach the HifzHub server. Check your connection and try again.", 0);
  }
  const data = await response.json().catch(() => ({}));
  if (!response.ok) throw new ApiError(data.error || `Request failed (${response.status}).`, response.status);
  return data;
}

// Runs an action, disables its control while it runs, and reports any error.
async function run(control, action, target = appMessage) {
  const session = state.session;
  if (control) {
    control.disabled = true;
    control.setAttribute("aria-busy", "true");
  }
  try {
    return await action();
  } catch (error) {
    if (state.session === session) fail(error, target);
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
  if (!Number.isFinite(diff)) return "at an unknown time";
  let minutes = Math.floor(Math.abs(diff) / 60_000);
  if (minutes === 0) return diff > 0 ? "in less than a minute" : "now";
  const days = Math.floor(minutes / 1440);
  const hours = Math.floor(minutes % 1440 / 60);
  minutes %= 60;
  const units = [[days, "day"], [hours, "hour"], [minutes, "minute"]];
  const text = units.filter(([n]) => n > 0).map(([n, unit]) => `${n} ${unit}${n === 1 ? "" : "s"}`).join(" ");
  return diff > 0 ? `in ${text}` : `${text} ago`;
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
    return ms <= Date.now()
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

// Use a visible answer slot; screen readers announce the missing word.
function renderMasked(container, text) {
  const parts = text.split("____");
  const nodes = [];
  parts.forEach((part, index) => {
    if (index > 0) nodes.push(h("span", { class: "blank", "aria-hidden": "true" }), h("span", { class: "rv-sr-only" }, "missing word"));
    nodes.push(part);
  });
  container.replaceChildren(...nodes);
  $("rv-task-copy").textContent = parts.length > 1 && parts.every(part => !part.trim())
    ? "Recall the entire ayah. It contains just one word." : "Recall the missing word in this ayah.";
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

// Enter advances from username; the final password field submits normally.
usernameInput.addEventListener("keydown", event => {
  if (event.key !== "Enter" || event.isComposing || event.keyCode === 229 || event.ctrlKey || event.altKey || event.metaKey) return;
  event.preventDefault();
  if (authSubmit.disabled) return;
  if (!usernameInput.value.trim()) {
    setNotice(authMessage, "Enter a username.", "error");
    return;
  }
  passwordInput.focus();
});

authForm.addEventListener("submit", async event => {
  event.preventDefault();
  if (authSubmit.disabled) return;
  const username = usernameInput.value.trim();
  const password = passwordInput.value;
  const problem = checkCredentials(username, password);
  if (problem) {
    setNotice(authMessage, problem, "error");
    (!username || bytes(username) > MAX_USERNAME_BYTES ? usernameInput : passwordInput).focus();
    return;
  }

  await run(authSubmit, async () => {
    setNotice(authMessage, authMode === "login" ? "Logging you in…" : "Creating your account…");
    const path = authMode === "login" ? "/login" : "/signup";
    const data = await api(path, { method: "POST", json: { username, password } });
    passwordInput.value = "";
    setNotice(authMessage);
    if (data.is_admin) {
      await api("/logout", { method: "POST", token: data.token }).catch(() => { });
      setNotice(authMessage, "Invalid username or password.", "error");
      return;
    }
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
  stopLeaderboard();
  state.session = session;
  sessionStorage.setItem(SESSION_KEY, JSON.stringify(session));
  $("whoami").textContent = session.username;
  $("whoami").title = session.username;
  document.querySelector(".account-avatar").textContent = Array.from(session.username)[0]?.toUpperCase() || "H";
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
  stopLeaderboard();
  stopReadiness();
  ++progressSeq; ++historySeq; ++surahSeq; ++searchSeq;
  clearTimeout(searchTimer);
  leaderboardSignature = null;
  quizOperation = null;
  memorizationOperation = null;
  syncMemorizationButtons();
  setQuizBusy(false);
  state.session = null;
  stopUndoPolling();
  state.quiz = null;
  state.surah = null;
  state.tab = null;
  state.lastAyahId = 0;
  sessionStorage.removeItem(SESSION_KEY);
  clearPanels();
  appView.classList.add("hidden");
  authView.classList.remove("hidden");
  authForm.reset();
  $("whoami").textContent = "";
  $("whoami").removeAttribute("title");
  document.querySelector(".account-avatar").textContent = "H";
  setAuthMode("login");
  setNotice(authMessage, message, kind);
  usernameInput.focus({ preventScroll: true });
  window.scrollTo(0, 0);
}

// Empties every panel so the next student never sees the previous student's data.
function clearPanels() {
  for (const id of ["stat-memorized", "stat-forgotten", "stat-not", "stat-points", "stat-accuracy", "stat-attempts"]) {
    $(id).textContent = "–";
  }
  for (const id of ["recent-list", "history-list", "leaderboard-list", "ayah-list", "surah-grid", "snapshot-list"]) {
    $(id).replaceChildren();
  }
  $("surah-detail").hidden = true;
  $("leaderboard-status").textContent = "Open this page to load the latest rankings.";
  $("journey-progress").value = 0;
  $("journey-percent").textContent = "—";
  $("journey-copy").textContent = "Loading your progress…";
  invalidateGap();
  setNotice($("surah-action-message"));
  setNotice($("revision-undo-message"));
  $("revision-due-count").textContent = "—";
  $("revision-next-time").textContent = "Checking schedule…";
  $("revision-allowance").textContent = "—";
  $("revision-window").textContent = "Checking allowance…";
  $("revision-availability").textContent = "";
  $("rv-empty-title").textContent = "Ready to revise?";
  $("rv-empty-copy").textContent = "Open your next due ayah and recall the missing word.";
  $("revision-correction").hidden = true;
  $("revision-correct-word").textContent = "";
  $("from-input").value = "";
  $("to-input").value = "";
  searchInput.value = "";
  syncSearch();
  closeQuiz();
  setNotice(quizMessage);
  setNotice(appMessage);
  setNotice(historyMessage);
  setNotice($("snapshot-message"));
  ++snapshotSeq;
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
  if (changed && state.tab === "leaderboard") stopLeaderboard();
  if (changed && state.tab === "revise") stopReadiness();
  state.tab = tab;
  $("student-section-name").textContent = ({ revise: "Revise", surahs: "Surahs", progress: "Progress", leaderboard: "Leaderboard", snapshots: "Snapshots" })[tab];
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
  if (changed) {
    startUndoPolling();
    loadTab(tab);
  }
}

function loadTab(tab) {
  if (tab === "revise") { startReadiness(); return; }
  if (tab === "leaderboard") {
    startLeaderboard();
    return;
  }
  const loaders = {
    surahs: async () => {
      const previous = state.surah;
      await loadSurahList(searchInput.value);
      if (previous && state.surah === previous) await refreshSurah();
    },
    snapshots: loadSnapshots,
    progress: async () => {
      await refreshProgress();
      await loadHistory();
    },
  };
  if (state.session) run(null, loaders[tab]);
}

$$(".tabs .tab").forEach(button => {
  button.addEventListener("click", () => showTab(button.dataset.tab, { focusHeading: true }));
});

$("rv-view-progress").addEventListener("click", () => showTab("progress", { focusHeading: true }));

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

async function refreshProgress({ signal } = {}) {
  const session = state.session;
  if (!session) return;
  const seq = ++progressSeq;
  const data = await api("/progress", { token: session.token, signal });
  if (state.session !== session || seq !== progressSeq) return;
  renderReadiness(data);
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

function renderReadiness(data) {
  // Compatibility with older servers: show no invented numbers.
  const ready = Number.isFinite(data.due_now);
  $("revision-due-count").textContent = ready ? data.due_now : "—";
  $("revision-next-time").textContent = !ready ? "Schedule unavailable" : data.due_now > 0
    ? "Ready to revise" : data.next_due_minutes ? `Next ${relativeFromNow(data.next_due_minutes * 60000)} · ${dateTime(data.next_due_minutes * 60000)}` : "Memorize an ayah to begin";
  $("revision-allowance").textContent = ready ? `${data.submissions_left} / ${data.submission_limit}` : "—";
  $("revision-window").textContent = !ready ? "Allowance unavailable" : data.window_reset_at
    ? `Resets ${relativeFromNow(data.window_reset_at * 1000)} · ${dateTime(data.window_reset_at * 1000)}` : "New window starts with your next answer";
  $("revision-availability").textContent = !ready ? "" : data.maintenance_mode
    ? "Maintenance mode: revisions are paused." : data.submissions_left === 0 ? "Answer limit reached. Wait for the window to reset." : "";
  // A helpful idle state, without replacing an in-progress question or answer.
  let title = "Ready to revise?", copy = "Open your next due ayah and recall the missing word.";
  if (ready && data.maintenance_mode) {
    title = "Revisions are paused"; copy = "You can still browse your learning progress during maintenance.";
  } else if (ready && data.submissions_left === 0) {
    title = "Answer limit reached"; copy = "You can revise again when your allowance resets.";
  } else if (ready && data.due_now === 0) {
    title = data.next_due_minutes ? "You're up to date" : "Start with a Surah";
    copy = data.next_due_minutes ? "Your next revision time is shown above." : "Memorize an ayah in the Surahs library to start your revision schedule.";
  } else if (ready && data.due_now > 0) {
    title = `${data.due_now} revision${data.due_now === 1 ? "" : "s"} ready`;
  }
  $("rv-empty-title").textContent = title;
  $("rv-empty-copy").textContent = copy;
}
function stopReadiness() {
  ++readinessGeneration;
  clearTimeout(readinessTimer);
  readinessTimer = null;
  readinessController?.abort();
  readinessController = null;
}
function startReadiness() {
  stopReadiness();
  if (!state.session || state.tab !== "revise" || document.hidden) return;
  const generation = readinessGeneration, session = state.session;
  const current = () => generation === readinessGeneration && state.session === session && state.tab === "revise" && !document.hidden;
  const tick = async () => {
    if (!current()) return;
    const controller = new AbortController();
    readinessController = controller;
    const timeout = setTimeout(() => controller.abort(), 10000);
    try { await refreshProgress({ signal: controller.signal }); }
    catch (error) {
      if (current()) {
        if (error.status === 401) fail(error);
        else $("revision-availability").textContent = "Could not refresh schedule. Showing last known values.";
      }
    }
    finally {
      clearTimeout(timeout);
      if (readinessController === controller) readinessController = null;
      if (current()) readinessTimer = setTimeout(tick, READINESS_REFRESH_MS);
    }
  };
  void tick();
}

async function refreshAll() {
  invalidateGap();
  await refreshProgress();
  if (state.surah) await refreshSurah();
  if (!memorizationOperation) await refreshUndo(true);
}

/* ==========================================================================
   Revise tab
   ========================================================================== */

// Optional Arabic 101 unshifted letter mapping (not a full OS keyboard).
const ARABIC_STANDARD_PAIRS = [
  ["`", "ذ"], ["q", "ض"], ["w", "ص"], ["e", "ث"], ["r", "ق"], ["t", "ف"],
  ["y", "غ"], ["u", "ع"], ["i", "ه"], ["o", "خ"], ["p", "ح"], ["[", "ج"], ["]", "د"],
  ["a", "ش"], ["s", "س"], ["d", "ي"], ["f", "ب"], ["g", "ل"], ["h", "ا"],
  ["j", "ت"], ["k", "ن"], ["l", "م"], [";", "ك"], ["'", "ط"],
  ["z", "ئ"], ["x", "ء"], ["c", "ؤ"], ["v", "ر"], ["b", "لا"], ["n", "ى"],
  ["m", "ة"], [",", "و"], [".", "ز"], ["/", "ظ"],
];
// Custom HifzHub phonetic layout: close sounds and Arabizi-style numbers.
// Every key is a single unmodified physical key; all 38 on-screen keys
// have distinct shortcuts. No Shift combinations or transliteration guesses.
const ARABIC_PHONETIC_PAIRS = [
  ["a", "ا"], ["b", "ب"], ["t", "ت"], ["c", "ث"], ["j", "ج"],
  ["7", "ح"], ["5", "خ"], ["d", "د"], ["v", "ذ"], ["r", "ر"],
  ["z", "ز"], ["s", "س"], ["x", "ش"], ["9", "ص"], ["8", "ض"],
  ["6", "ط"], ["4", "ظ"], ["3", "ع"], ["g", "غ"], ["f", "ف"],
  ["q", "ق"], ["k", "ك"], ["l", "ل"], ["m", "م"], ["n", "ن"],
  ["h", "ه"], ["w", "و"], ["y", "ي"], ["2", "ء"], ["e", "ة"],
  ["1", "أ"], ["i", "إ"], ["p", "آ"], ["0", "ٱ"],
  ["u", "ى"], ["o", "ؤ"], [";", "ئ"], ["/", "لا"],
];
const ARABIC_MAIN_LETTERS = Array.from("ابتثجحخدذرزسشصضطظعغفقكلمنهويءة");
const ARABIC_EXTRA_LETTERS = ["أ", "إ", "آ", "ٱ", "ى", "ؤ", "ئ", "لا"];
const ARABIC_MAPS = { phonetic: new Map(ARABIC_PHONETIC_PAIRS), standard: new Map(ARABIC_STANDARD_PAIRS), off: new Map() };
const arabicKeyboard = $("arabic-keyboard");
const arabicMapMode = $("arabic-map-mode");
const arabicKeyboardFeedback = $("arabic-keyboard-feedback");
const arabicMappingPreference = "hifzhub-arabic-layout-v2";
let quizInputValidationError = false;
function showQuizInputError(message) {
  quizInputValidationError = true;
  setNotice(quizMessage, message, "error");
  quizInput.focus({ preventScroll: true });
  quizMessage.scrollIntoView({ block: "nearest" });
}
const graphemeSegmenter = typeof Intl.Segmenter === "function"
  ? new Intl.Segmenter("ar", { granularity: "grapheme" }) : null;

function canEditQuizAnswer() {
  return Boolean(state.session && state.quiz && !quizOperation && !quizInput.disabled && !quizForm.hidden);
}

// selectionStart/End use logical UTF-16 offsets, even for right-to-left text.
// setRangeText preserves the insertion point and replaces selected text.
function replaceQuizSelection(text, start = quizInput.selectionStart, end = quizInput.selectionEnd) {
  if (!canEditQuizAnswer()) return;
  const value = quizInput.value;
  const next = value.slice(0, start) + text + value.slice(end);
  // Always allow deletions, including from an oversized pasted answer.
  if (bytes(next.trim()) > MAX_ANSWER_BYTES && bytes(next) >= bytes(value)) {
    arabicKeyboardFeedback.textContent = "The answer is too long. Delete some characters first.";
    return;
  }
  quizInput.setRangeText(text, start, end, "end");
  quizInput.dispatchEvent(new Event("input", { bubbles: true }));
}

function deleteQuizCharacter() {
  if (!canEditQuizAnswer()) return;
  const start = quizInput.selectionStart;
  const end = quizInput.selectionEnd;
  if (start !== end) {
    replaceQuizSelection("", start, end);
  } else if (start > 0) {
    const prefix = quizInput.value.slice(0, start);
    let previous = start;
    // Delete a grapheme (a letter and any attached marks), when supported.
    if (graphemeSegmenter) {
      for (const segment of graphemeSegmenter.segment(prefix)) previous = segment.index;
    } else {
      previous = start - Array.from(prefix).pop().length;
    }
    replaceQuizSelection("", previous, start);
  }
}

function renderArabicKey(container, letter, physicalKey = "") {
  const hint = physicalKey;
  const button = h("button", {
    class: "arabic-key", type: "button",
    "aria-label": physicalKey ? `Arabic ${letter}, shortcut ${physicalKey}` : `Arabic ${letter}`,
    title: physicalKey ? `${physicalKey} → ${letter}` : letter,
    onclick: () => replaceQuizSelection(letter),
  }, h("span", { class: "arabic-key-letter", lang: "ar", dir: "rtl" }, letter),
    h("span", { class: "arabic-key-hint", "aria-hidden": "true" }, hint || ""));
  container.append(button);
}

function renderArabicKeys() {
  const map = ARABIC_MAPS[arabicMapMode.value];
  const hints = new Map(Array.from(map, ([key, letter]) => [letter, key]));
  for (const [id, letters] of [["arabic-keys", ARABIC_MAIN_LETTERS], ["arabic-extra-keys", ARABIC_EXTRA_LETTERS]]) {
    const container = $(id);
    container.replaceChildren();
    for (const letter of letters) renderArabicKey(container, letter, hints.get(letter) || "");
  }
}

// Mouse clicks on keys keep the input selection/focus. Touch and keyboard
// activation remain native, so mobile keyboards and Tab navigation still work.
arabicKeyboard.addEventListener("mousedown", event => {
  if (event.button === 0 && event.target.closest("button") && document.activeElement === quizInput)
    event.preventDefault();
});
$("arabic-clear").addEventListener("click", () => replaceQuizSelection("", 0, quizInput.value.length));
$("arabic-space").addEventListener("click", () => replaceQuizSelection(" "));
$("arabic-backspace").addEventListener("click", deleteQuizCharacter);

try {
  const stored = localStorage.getItem(arabicMappingPreference);
  arabicMapMode.value = Object.hasOwn(ARABIC_MAPS, stored) ? stored :
    localStorage.getItem("hifzhub-arabic-key-mapping") === "off" ? "off" : "phonetic";
} catch { arabicMapMode.value = "phonetic"; }
function syncArabicMapping() {
  const mode = arabicMapMode.value;
  $("arabic-map-status").textContent = mode === "phonetic"
    ? "Match the small key labels as you type. No Shift needed."
    : mode === "standard" ? "Standard Arabic 101 letter positions. Follow the key labels."
      : "Mapping off. Type with your native Arabic keyboard or click the letters.";
  renderArabicKeys();
}
arabicMapMode.addEventListener("change", () => {
  try { localStorage.setItem(arabicMappingPreference, arabicMapMode.value); }
  catch { /* Storage may be disabled; typing still works. */ }
  syncArabicMapping();
  if (matchMedia("(pointer: fine)").matches) quizInput.focus({ preventScroll: true });
});
syncArabicMapping();

quizInput.addEventListener("keydown", event => {
  // Never remap browser shortcuts, IME composition, or native Arabic input.
  const mode = arabicMapMode.value;
  if (mode === "off" || !canEditQuizAnswer() || event.defaultPrevented ||
    event.isComposing || event.keyCode === 229 || event.ctrlKey || event.metaKey || event.altKey) return;
  const key = event.key.toLowerCase();
  const map = ARABIC_MAPS[mode];
  const letter = map.get(key);
  if (!letter) {
    if (mode === "phonetic" && /^[a-z0-9]$/.test(key)) {
      event.preventDefault();
      arabicKeyboardFeedback.textContent = `No shortcut for ${key.toUpperCase()}. Choose a labelled letter on the keyboard.`;
    }
    return;
  }
  event.preventDefault();
  replaceQuizSelection(letter);
  const button = Array.from(arabicKeyboard.querySelectorAll(".arabic-key"))
    .find(keyButton => keyButton.querySelector(".arabic-key-letter").textContent === letter);
  if (button) {
    button.classList.add("is-pressed");
    setTimeout(() => button.classList.remove("is-pressed"), 150);
  }
});
quizInput.addEventListener("input", () => {
  if (quizInputValidationError) {
    quizInputValidationError = false;
    setNotice(quizMessage);
  }
  arabicKeyboardFeedback.textContent = bytes(quizInput.value.trim()) > MAX_ANSWER_BYTES
    ? "The answer is too long. Delete some characters first." : "";
});

function closeQuiz() {
  state.quiz = null;
  $("rv-empty").hidden = false;
  $("rv-session-label").textContent = "Ready when you are";
  $("rv-quiz-description").textContent = "Your earliest due ayah comes first.";
  quizForm.hidden = true;
  $("quiz-context").textContent = "";
  quizInput.value = "";
  quizInputValidationError = false;
  arabicKeyboardFeedback.textContent = "";
}

function setQuizBusy(busy) {
  $("next-revision-btn").disabled = busy;
  quizForm.querySelector('button[type="submit"]').disabled = busy;
  quizInput.disabled = busy;
  arabicKeyboard.disabled = busy;
}

// One quiz request at a time; ignore any response from a signed-out session.
async function runQuiz(action) {
  if (!state.session || quizOperation) return;
  const session = state.session;
  const operation = {};
  quizOperation = operation;
  setQuizBusy(true);
  const current = () => state.session === session && quizOperation === operation;
  try {
    await action(session.token, current);
  } catch (error) {
    if (current()) {
      fail(error, quizMessage);
      if (state.session === session && state.tab === "revise") quizMessage.scrollIntoView({ block: "nearest" });
    }
  } finally {
    if (quizOperation === operation) {
      quizOperation = null;
      setQuizBusy(false);
    }
  }
}

$("next-revision-btn").addEventListener("click", () => runQuiz(async (token, current) => {
  const { revision, message } = await api("/revisions/next", { token });
  if (!current()) return;
  if (!revision) {
    closeQuiz();
    setNotice(quizMessage, message || "No revisions due right now.");
    return;
  }
  if (!revision.quiz_id) throw new Error("The server needs the updated revision API.");
  if (state.quiz?.quizId === revision.quiz_id) {
    setNotice(quizMessage, "Continue your current revision. The question has not changed.");
    return;
  }
  closeQuiz();
  $("revision-correction").hidden = true;
  $("revision-correct-word").textContent = "";
  $("rv-empty").hidden = true;
  $("rv-session-label").textContent = "Revision in progress";
  $("rv-quiz-description").textContent = "Fill in the blank to complete this revision.";
  state.quiz = { id: revision.id, quizId: revision.quiz_id, surah: revision.surah, ayahNumber: revision.ayah_number };
  renderMasked($("quiz-text"), revision.masked_text);
  quizForm.hidden = false;
  $("quiz-context").textContent = `${surahName(revision.surah)} · Ayah ${revision.ayah_number}`;
  setNotice(quizMessage);
  // Focus after runQuiz re-enables the input, not while it is disabled.
  requestAnimationFrame(() => {
    if (state.session?.token === token && state.quiz?.quizId === revision.quiz_id && state.tab === "revise") {
      // Bring the entire question into view, rather than jumping to the input
      // and leaving the ayah above the viewport. Avoid mobile keyboard pop-up.
      if (matchMedia("(pointer: fine)").matches) quizInput.focus({ preventScroll: true });
      const card = quizForm.closest(".rv-quiz");
      const rect = card.getBoundingClientRect();
      if (rect.top < 0 || quizInput.getBoundingClientRect().bottom > window.innerHeight)
        card.scrollIntoView({ block: "start", behavior: "auto" });
    }
  });
}));

quizForm.addEventListener("submit", event => {
  event.preventDefault();
  const quiz = state.quiz;
  const answer = quizInput.value.trim();
  if (!quiz) {
    setNotice(quizMessage, "Get a revision first.", "error");
    return;
  }
  if (!answer) {
    showQuizInputError("Type the missing word first.");
    return;
  }
  // Catch accidental Latin typing or an answer containing only marks before
  // submitting a graded attempt. Real Arabic answers are still graded by C++.
  const hasArabicLetter = Array.from(answer).some(c => /\p{Script=Arabic}/u.test(c) && /\p{Letter}/u.test(c));
  if (!hasArabicLetter || /\p{Script=Latin}/u.test(answer) || /\s/u.test(answer)) {
    showQuizInputError("Enter one Arabic word using the Arabic keyboard. Harakat are optional.");
    return;
  }
  if (bytes(answer) > MAX_ANSWER_BYTES) {
    showQuizInputError("That answer is too long.");
    return;
  }

  quizInputValidationError = false;
  runQuiz(async (token, current) => {
    try {
      const result = await api(`/revisions/${quiz.id}/answer`, {
        method: "POST",
        token,
        form: { answer, quiz_id: quiz.quizId },
      });
      if (!current()) return;
      state.lastAyahId = quiz.id;
      closeQuiz();
      $("revision-correction").hidden = result.correct || !result.expected_word;
      $("revision-correct-word").textContent = result.expected_word || "";
      const due = result.correct && result.due_minutes
        ? ` Scheduled for ${dateTime(result.due_minutes * 60000)}.` : "";
      const remaining = result.submissions_left;
      setNotice(
        quizMessage,
        `${result.message}${due} ${remaining} quiz answer${remaining === 1 ? "" : "s"} left in this window.`,
        result.correct ? "success" : "error",
      );
      if (state.tab === "revise") quizMessage.scrollIntoView({ block: "nearest", behavior: "auto" });
      await refreshAll();
    } catch (error) {
      if (!current()) return;
      if (error.status === 409) closeQuiz();
      if (error.status === 429 || error.status === 423) await refreshProgress().catch(() => { });
      throw error;
    }
  });
});

// One global LIFO stack. The Surahs button may undo its top only in that Surah.
function syncMemorizationButtons() {
  const busy = Boolean(memorizationOperation);
  for (const button of $$(".ayah-memorize")) button.disabled = busy;
  const entry = undoPreview?.entry;
  const match = entry && state.surah?.number === entry.surah;
  const blocked = undoPreview?.maintenance || undoPreview?.storage_unavailable;
  const available = Boolean(state.session && entry && undoStatus === "ready" && !blocked && !busy);
  $("undo-btn").disabled = !available;
  $("surah-undo-btn").disabled = !available || !match;
  const open = $("surah-undo-open");
  open.hidden = !entry || Boolean(match) || undoStatus !== "ready";
  open.disabled = busy;
  if (entry && !match) open.textContent = `Open ${surahName(entry.surah)} →`;
  const name = entry ? `${surahName(entry.surah)} · Ayah ${entry.ayah_number}` :
    undoStatus === "loading" ? "Checking availability…" : undoStatus === "error" ? "Undo availability could not be checked" : "No memorization to undo";
  const effect = entry ? `Returns to ${entry.previous_status} · −${entry.points_awarded} points` : "Only unchanged memorization actions can be undone.";
  const reason = undoPreview?.maintenance ? "Undo is paused during maintenance." : undoPreview?.storage_unavailable ? "Undo is unavailable until storage is recovered." : "";
  const set = (id, text) => { if ($(id).textContent !== text) $(id).textContent = text; };
  set("revision-undo-name", name);
  set("revision-undo-effect", reason || effect);
  set("surah-undo-name", entry ? name : "");
  set("surah-undo-hint", reason || (entry ? (match ? "Latest memorization in this Surah" : "Latest memorization is in another Surah") : name));
  set("surah-undo-effect", entry ? effect : "Only the latest eligible memorization can be undone.");
}

function clearUndoPreview() {
  ++undoSeq;
  undoController?.abort();
  undoController = null;
  undoPreview = null;
  undoStatus = "loading";
  syncMemorizationButtons();
}

async function refreshUndo(clear = false) {
  if (clear) clearUndoPreview();
  const session = state.session;
  if (!session || memorizationOperation || undoController || document.hidden || !["revise", "surahs"].includes(state.tab)) return;
  const seq = ++undoSeq;
  const controller = new AbortController();
  undoController = controller;
  const timeout = setTimeout(() => controller.abort(), 8000);
  try {
    const data = await api("/undo", { token: session.token, signal: controller.signal });
    if (state.session !== session || seq !== undoSeq) return;
    if (!Object.hasOwn(data, "entry")) throw new Error("Update the backend to use Undo.");
    undoPreview = data;
    undoStatus = "ready";
  } catch (error) {
    if (state.session !== session || seq !== undoSeq) return;
    undoPreview = null;
    undoStatus = "error";
    if (error.status === 401) fail(error);
  } finally {
    clearTimeout(timeout);
    if (undoController === controller) undoController = null;
    if (state.session === session && seq === undoSeq) syncMemorizationButtons();
  }
}

function stopUndoPolling() {
  clearInterval(undoTimer);
  undoTimer = null;
  clearUndoPreview();
}

function startUndoPolling() {
  stopUndoPolling();
  if (!state.session || document.hidden || !["revise", "surahs"].includes(state.tab)) return;
  void refreshUndo();
  undoTimer = setInterval(() => void refreshUndo(), 5000);
}

async function runMemorization(action, target) {
  if (!state.session || memorizationOperation) return;
  const session = state.session;
  const operation = {};
  memorizationOperation = operation;
  clearUndoPreview();
  try {
    await action(session);
  } catch (error) {
    if (state.session === session) fail(error, target);
  } finally {
    if (memorizationOperation === operation) {
      memorizationOperation = null;
      await refreshUndo(true);
      syncMemorizationButtons();
    }
  }
}

async function refreshAfterMemorization(session, target, message) {
  try {
    await refreshAll();
    return true;
  } catch (error) {
    if (state.session === session) {
      if (error.status === 401) fail(error, target);
      else setNotice(target, `${message} Refresh the page to reload progress.`, "success");
    }
    return false;
  }
}

async function undoMemorization(target, surah = 0) {
  const entry = undoPreview?.entry;
  if (!entry || undoStatus !== "ready" || undoPreview.maintenance || undoPreview.storage_unavailable || (surah && entry.surah !== surah)) return;
  await runMemorization(async session => {
    setNotice($("surah-action-message"));
    setNotice($("revision-undo-message"));
    setNotice(target, "Undoing memorization…");
    const result = await api("/undo", {
      method: "POST", token: session.token,
      form: { ayah_id: entry.ayah_id, version: entry.version, surah }
    });
    if (state.session !== session) return;
    if (state.quiz?.id === result.ayah_id) {
      closeQuiz();
      setNotice(quizMessage, "That revision changed. Get the next revision again.");
    }
    state.lastAyahId = result.ayah_id;
    const message = `Undone: ${ayahName(result.ayah_id)}. Previous status restored and memorization reward removed.`;
    setNotice(target, message, "success");
    await refreshAfterMemorization(session, target, message);
  }, target);
}

$("undo-btn").addEventListener("click", () => undoMemorization($("revision-undo-message")));
$("surah-undo-btn").addEventListener("click", () => {
  if (state.surah) undoMemorization($("surah-action-message"), state.surah.number);
});
$("surah-undo-open").addEventListener("click", () => {
  const entry = undoPreview?.entry;
  if (entry) run(null, () => openSurah({ number: entry.surah, name: surahName(entry.surah) }, entry.ayah_id));
});

function invalidateGap() {
  ++gapGeneration;
  setNotice($("revision-gap-message"));
  $("nearest-result").hidden = true;
  $("nearest-result").replaceChildren();
}

$("nearest-btn").addEventListener("click", event => run(event.currentTarget, async () => {
  const session = state.session;
  invalidateGap();
  const generation = gapGeneration;
  const current = () => state.session === session && generation === gapGeneration;
  const box = $("nearest-result");
  try {
    const result = await api("/ayahs/nearest", {
      token: session.token,
      query: { from: state.lastAyahId },
    });
    if (!current()) return;
    const target = { number: result.surah, name: surahName(result.surah) };
    const forgotten = result.status === "Forgotten";
    box.hidden = false;
    box.replaceChildren(
      h("strong", {}, forgotten ? "Relearn a forgotten ayah" : "Learn your next ayah"),
      h("p", {}, `${target.name} · Ayah ${result.ayah}`),
      statusBadge(result.status),
      h("button", {
        class: "btn btn-ghost btn-sm", type: "button",
        onclick: () => run(null, async () => {
          if (!current()) return;
          showTab("surahs");
          await openSurah(target, result.id);
        }),
      }, "Open ayah →"));
  } catch (error) {
    if (!current()) return;
    if (error.status === 404) {
      box.hidden = false;
      box.replaceChildren(h("p", {}, "All ayat are memorized. Keep up with your scheduled revisions."));
    } else {
      throw error;
    }
  }
}, $("revision-gap-message")));

/* ==========================================================================
   Surahs tab
   ========================================================================== */

const normalizeName = text => text.toLowerCase().replace(/[^a-z]/g, "");

// Use the server BST prefix matches first, then supplement with fragments
// in the public name list, without repeating a result.
async function findSurahs(text) {
  const query = text.trim().slice(0, MAX_SEARCH_CHARS);
  if (!query) return state.surahs;
  const { surahs } = await api("/surahs/search", { query: { name: query } });
  const needle = normalizeName(query);
  if (!needle) return surahs;
  const seen = new Set(surahs.map(surah => surah.number));
  return [...surahs, ...state.surahs.filter(surah => !seen.has(surah.number) && normalizeName(surah.name).includes(needle))];
}

async function loadSurahList(text = "") {
  const seq = ++searchSeq, session = state.session;
  const surahs = await findSurahs(text);
  if (seq !== searchSeq || state.session !== session) return; // a newer search has started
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

async function openSurah(surah, ayahId = null) {
  const session = state.session;
  if (!session) return;
  state.surah = surah;
  setNotice($("surah-action-message"));
  void refreshUndo(true);
  $("reset-surah-btn").disabled = true;
  $("reset-eligibility").textContent = "Checking revision cycle…";
  for (const chip of $$(".surah-chip")) {
    chip.setAttribute("aria-pressed", String(Number(chip.dataset.number) === surah.number));
  }
  $("surah-detail").hidden = false;
  $("surah-heading").textContent = surah.name;
  $("surah-meta").textContent = `Surah ${surah.number}`;
  await refreshSurah();
  if (state.session !== session || state.surah !== surah || state.tab !== "surahs") return;
  if (ayahId !== null) {
    focusAyah(ayahId);
    return;
  }
  $("surah-heading").focus({ preventScroll: true });
  $("surah-detail").scrollIntoView({ behavior: reduceMotion ? "auto" : "smooth", block: "start" });
}

async function refreshSurah() {
  const surah = state.surah;
  if (!surah || !state.session) return;
  const token = state.session.token, seq = ++surahSeq;
  const [mastery, list] = await Promise.all([
    api(`/surahs/${surah.number}/mastery`, { token }),
    api(`/surahs/${surah.number}/ayahs`, { token, query: { sort: state.sort } }),
  ]);
  if (state.session?.token !== token || state.surah !== surah || seq !== surahSeq) return; // newer request or session

  $("mastery-percent").textContent = `${mastery.percent}%`;
  $("mastery-fill").style.width = `${mastery.percent}%`;
  $("mastery-count").textContent = `${mastery.memorized} of ${mastery.total} ayat memorized`;
  const canReset = mastery.reset_allowed === true;
  $("reset-surah-btn").disabled = !canReset || resetInProgress;
  $("reset-eligibility").textContent = canReset
    ? "Initial revision cycle complete. You may restart this Surah or continue revising."
    : `${mastery.cycle_completed ?? 0} of ${mastery.total} ayat have completed all ${mastery.cycle_required ?? 5} initial revisions. Restart unlocks when every ayah completes the cycle.`;
  renderAyahs(list.ayahs);
}

$("sort-select").addEventListener("change", event => {
  state.sort = event.target.value;
  run(null, refreshSurah);
});

let resetInProgress = false;
$("reset-surah-btn").addEventListener("click", async () => {
  const surah = state.surah;
  const token = state.session?.token;
  if (!surah || !token || resetInProgress || $("reset-surah-btn").disabled) return;
  resetInProgress = true;
  $("reset-surah-btn").disabled = true;
  try {
    const confirmed = await askConfirm({
      title: `Restart ${surah.name}?`,
      text: "Every ayah returns to Not Memorized. Earned points and history stay. You may earn memorization points again in the new cycle.",
      label: "Restart Surah",
      danger: true,
    });
    if (!confirmed || state.session?.token !== token || state.surah !== surah) return;
    await run(null, async () => {
      const result = await api(`/surahs/${surah.number}/reset`, { method: "POST", token });
      if (state.session?.token !== token) return;
      if (state.quiz?.surah === surah.number) {
        closeQuiz();
        setNotice(quizMessage, "The Surah was restarted. Get the next revision again.");
      }
      invalidateGap();
      setNotice($("surah-action-message"));
      setNotice(appMessage, `Restarted ${result.reset} ayat in ${surah.name}. Earned points retained.`, "success");
      await refreshProgress();
      await refreshUndo(true);
    });
  } finally {
    resetInProgress = false;
    if (state.session?.token === token && state.surah) await run(null, refreshSurah);
  }
});

function renderAyahs(ayahs) {
  const list = $("ayah-list");
  if (!ayahs.length) {
    list.replaceChildren(h("p", { class: "muted" }, "No ayat found."));
    return;
  }
  list.replaceChildren(...ayahs.map(ayahCard));
  syncMemorizationButtons();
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
        class: "btn btn-primary btn-sm ayah-memorize",
        type: "button",
        "aria-label": `Mark ayah ${ayah.ayah_number} as memorized`,
        onclick: event => markMemorized(ayah, event.currentTarget),
      }, ayah.status === "Forgotten" ? "Memorize again" : "Mark as Memorized")));

  card.addEventListener("focusin", () => { state.lastAyahId = ayah.id; });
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
  if (control?.disabled) return;
  const target = $("surah-action-message");
  await runMemorization(async session => {
    setNotice($("revision-undo-message"));
    setNotice(target, "Saving memorization…");
    const result = await api(`/ayahs/${ayah.id}/memorize`, { method: "POST", token: session.token });
    if (state.session !== session) return;
    state.lastAyahId = ayah.id;
    const message = `${ayahName(ayah.id)} memorized. Next revision ${relativeFromNow(result.due_minutes * 60_000)}. Check Undo above to reverse this memorization.`;
    setNotice(target, message, "success");
    if (await refreshAfterMemorization(session, target, message) && state.session === session && state.tab === "surahs") focusAyah(ayah.id);
  }, target);
}

function focusAyah(id) {
  const card = document.querySelector(`.ayah[data-ayah="${id}"]`);
  if (!card) return;
  card.focus({ preventScroll: true });
  card.scrollIntoView({ block: "nearest", behavior: "auto" });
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
  const session = state.session, seq = ++historySeq;
  if (!session) return;
  const fromValue = $("from-input").value;
  const toValue = $("to-input").value;
  const from = toSeconds(fromValue);
  const to = toSeconds(toValue);

  if (from !== undefined && to !== undefined && from > to) {
    setNotice(historyMessage, "The start is after the end. Change one of the dates and try again.", "error");
    return;
  }

  const { history } = await api("/history", { token: session.token, query: { from, to } });
  if (state.session !== session || seq !== historySeq) return;
  const events = history.map(normalizeHistory).reverse(); // newest first

  const passes = events.filter(event => event.event === "quiz_pass").length;
  const fails = events.filter(event => event.event === "quiz_fail").length;
  const attempts = passes + fails;
  $("stat-accuracy").textContent = attempts ? `${Math.round((passes / attempts) * 100)}%` : "–";
  $("stat-attempts").textContent = attempts;

  const count = events.length;
  const summary = `${count} ${count === 1 ? "event" : "events"} ${fromValue || toValue ? "in this period" : "in total"}.`;
  setNotice(historyMessage, summary + (count > 200 ? " Showing the latest 200 events." : ""));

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
      h("span", {}, event.event === "restore" ? "Snapshot restored · All progress" : `${EVENT_LABELS[event.event] ?? event.event} · ${ayahName(event.ayah_id)}`),
      h("time", { class: "muted small", datetime: new Date(event.time * 1000).toISOString() },
        dateTime(event.time * 1000))))
    : [h("li", { class: "muted" }, emptyText)]));
}

/* ---------- Huffman snapshots ---------- */
let snapshotSeq = 0;
async function loadSnapshots() {
  const session = state.session, seq = ++snapshotSeq;
  if (!session) return;
  const { snapshots } = await api("/snapshots", { token: session.token, query: { own: 1 } });
  if (session !== state.session || seq !== snapshotSeq) return;
  $("snapshot-list").replaceChildren(...(snapshots.length ? snapshots.map(s => {
    const savings = Math.round(100 * (1 - s.stored_bytes / s.original_bytes));
    const restore = h("button", {
      class: "btn btn-ghost", type: "button", onclick: async () => {
        if (state.session !== session || $("confirm-dialog").open) return;
        const confirmed = await askConfirm({
          title: `Restore snapshot #${s.snapshot_id}?`,
          text: `Your current progress and points will be replaced by the saved state (${s.memorized} memorized, ${s.points} points). History and used quiz attempts remain.`, label: "Restore snapshot", danger: true
        });
        if (!confirmed || state.session !== session) return;
        await run(restore, async () => {
          await api(`/snapshots/${s.snapshot_id}/restore`, { method: "POST", token: session.token });
          if (state.session !== session) return;
          quizOperation = null;
          setQuizBusy(false);
          closeQuiz();
          $("revision-correction").hidden = true;
          $("revision-correct-word").textContent = "";
          setNotice(quizMessage);
          setNotice($("surah-action-message"));
          setNotice($("revision-undo-message"));
          setNotice($("snapshot-message"), `Snapshot #${s.snapshot_id} restored.`, "success");
          await refreshAll();
          await loadSnapshots();
        }, $("snapshot-message"));
      }
    }, "Restore snapshot");
    return h("article", { class: "card snapshot-card" },
      h("div", { class: "snapshot-heading" }, h("h3", {}, `Snapshot #${s.snapshot_id}`), h("span", { class: "muted small" }, dateTime(s.timestamp * 1000))),
      h("div", { class: "snapshot-metrics" }, ...[["Memorized", s.memorized], ["Forgotten", s.forgotten], ["Points", s.points]].map(([label, value]) => h("div", {}, h("span", { class: "muted small" }, label), h("strong", {}, value)))),
      h("div", { class: "snapshot-storage" }, h("strong", {}, savings >= 0 ? `${savings}% storage saved` : `${-savings}% larger with metadata`),
        h("p", { class: "muted small" }, `${s.original_bytes.toLocaleString()} B original · ${s.encoded_bytes.toLocaleString()} B encoded bits · ${s.stored_bytes.toLocaleString()} B stored incl. metadata & index`)), restore);
  }) : [h("article", { class: "card" }, h("h3", {}, "No snapshots yet"), h("p", { class: "muted" }, "Save your current progress to create your first backup."))]));
}
$("snapshot-save").addEventListener("click", event => run(event.currentTarget, async () => {
  const session = state.session;
  if (!session) return;
  const result = await api("/snapshots", { method: "POST", token: session.token });
  if (session !== state.session) return;
  setNotice($("snapshot-message"), `Snapshot #${result.snapshot_id} saved.`, "success");
  await loadSnapshots();
}, $("snapshot-message")));
$("snapshot-refresh").addEventListener("click", event => run(event.currentTarget, loadSnapshots, $("snapshot-message")));

/* ==========================================================================
   Leaderboard tab
   ========================================================================== */

function stopLeaderboard() {
  ++leaderboardGeneration;
  clearTimeout(leaderboardTimer);
  leaderboardTimer = null;
  leaderboardController?.abort();
  leaderboardController = null;
}

function leaderboardActive() {
  return Boolean(state.session) && state.tab === "leaderboard" && !document.hidden;
}

function startLeaderboard() {
  stopLeaderboard();
  if (!leaderboardActive()) return;
  leaderboardRetry = LEADERBOARD_REFRESH_MS;
  $("leaderboard-status").textContent = "Checking latest rankings…";
  void pollLeaderboard(leaderboardGeneration, state.session);
}

async function pollLeaderboard(generation, session) {
  const current = () => generation === leaderboardGeneration &&
    state.session === session && leaderboardActive();
  if (!current()) return;
  const controller = new AbortController();
  leaderboardController = controller;
  const timeout = setTimeout(() => controller.abort(), 10000);
  let delay = LEADERBOARD_REFRESH_MS;
  try {
    const { leaders } = await api("/leaderboard", { token: session.token, signal: controller.signal });
    if (!current()) return;
    if (!Array.isArray(leaders)) throw new Error("Invalid leaderboard response.");
    const signature = JSON.stringify(leaders);
    if (signature !== leaderboardSignature) {
      const me = session.username;
      $("leaderboard-list").replaceChildren(...(leaders.length
        ? leaders.map(row => h("li", { class: row.username === me ? "lb-row me" : "lb-row" },
          h("span", { class: "lb-rank" }, `#${row.rank}`),
          h("span", {}, row.username, row.username === me ? h("span", { class: "you-tag" }, "You") : null),
          h("span", { class: "lb-points" }, `${row.points} pts`)))
        : [h("li", { class: "muted" }, "No points yet.")]));
      leaderboardSignature = signature;
    }
    leaderboardRetry = LEADERBOARD_REFRESH_MS;
    $("leaderboard-status").textContent = `Live · Checked ${new Date().toLocaleTimeString()}`;
  } catch (error) {
    if (!current()) return;
    if (error.status === 401) {
      endSession("Your session has ended. Please log in again.", "error");
      return;
    }
    leaderboardRetry = Math.min(LEADERBOARD_MAX_RETRY_MS, leaderboardRetry * 2);
    delay = leaderboardRetry;
    $("leaderboard-status").textContent = leaderboardSignature === null
      ? `Could not load rankings. Retrying in ${delay / 1000}s.`
      : `Connection unavailable. Showing last known rankings. Retrying in ${delay / 1000}s.`;
  } finally {
    clearTimeout(timeout);
    if (leaderboardController === controller) leaderboardController = null;
    // Schedule only after this request finishes: no overlapping polls.
    if (current()) leaderboardTimer = setTimeout(() => pollLeaderboard(generation, session), delay);
  }
}

document.addEventListener("visibilitychange", () => {
  if (document.hidden) { stopLeaderboard(); stopReadiness(); stopUndoPolling(); }
  else {
    startUndoPolling();
    if (leaderboardActive()) startLeaderboard();
    else if (state.tab === "revise") startReadiness();
  }
});

/* ==========================================================================
   Start-up
   ========================================================================== */

// Remove the obsolete preference from earlier versions.
try { localStorage.removeItem("hifzhub-text-scale"); } catch (_) { /* optional storage */ }
setAuthMode("login");

const savedSession = readSavedSession();
if (savedSession?.isAdmin) endSession("Please sign in again.", "error");
else if (savedSession) startSession(savedSession);