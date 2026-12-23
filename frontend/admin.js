"use strict";

/* ==========================================================================
   HifzHub · admin control panel
   Reads and writes /admin/config. Every change applies to the next request.

   Rules for this page:
   - The form always shows what the server stores, unless the admin is
     editing. Edits are never overwritten by the 5-second refresh.
   - "Load defaults" fills in the defaults but saves nothing until Save.
   - The access switches (sign-ups and maintenance) are never reset by
     "Load defaults", so a reset cannot reopen sign-ups or end maintenance.
   - Revision steps use integer minutes internally. Each can be edited in minutes, hours or days.
   ========================================================================== */

const $ = id => document.getElementById(id);
const $$ = selector => document.querySelectorAll(selector);
const API = (document.querySelector('meta[name="hifzhub-api"]')?.content ?? "").replace(/\/$/, "");
const ADMIN_KEY = "hifzhub-admin";
const REFRESH_MS = 5000;
const reduceMotion = window.matchMedia("(prefers-reduced-motion: reduce)").matches;

// The defaults from the project specification.
const DEFAULTS = Object.freeze({
  max_submissions_per_window: 15,
  window_duration_seconds: 3600,
  points_per_new_ayah: 10,
  points_per_revision: 5,
  weak_ayah_priority_boost: 50,
  interval_1_minutes: 1440,
  interval_2_minutes: 4320,
  interval_3_minutes: 10080,
  interval_4_minutes: 20160,
  interval_5_minutes: 43200,
  allow_registrations: 1,
  system_lock_mode: 0,
});
const SETTINGS = Object.keys(DEFAULTS);
const ACCESS_KEYS = ["allow_registrations", "system_lock_mode"];
const TUNING_KEYS = SETTINGS.filter(key => !ACCESS_KEYS.includes(key));
const INTERVALS = ["interval_1_minutes", "interval_2_minutes", "interval_3_minutes", "interval_4_minutes", "interval_5_minutes"];
const MIN_INTERVAL = 1;
const MAX_INTERVAL = 3650 * 1440;
const unitFor = key => $("unit-" + key);
const INTERVAL_TIMING = [
  "After memorizing",
  "After 1st correct",
  "After 2nd correct",
  "After 3rd correct",
  "After 4th+ correct",
];

/* ---------- Text formatting ---------- */

function plural(n, word) {
  return `${n} ${word}${n === 1 ? "" : "s"}`;
}

function humanDuration(seconds) {
  if (!Number.isFinite(seconds)) return "—";
  if (seconds < 60) return plural(seconds, "second");
  const hours = Math.floor(seconds / 3600);
  const minutes = Math.floor((seconds % 3600) / 60);
  const remainder = seconds % 60;
  return [hours && plural(hours, "hour"), minutes && plural(minutes, "minute"), remainder && plural(remainder, "second")]
    .filter(Boolean)
    .join(" ");
}

// Exact human-readable durations, for saved values and previews.
function humanMinutes(minutes) {
  if (!Number.isInteger(minutes) || minutes < MIN_INTERVAL || minutes > MAX_INTERVAL) return "—";
  const days = Math.floor(minutes / 1440);
  const hours = Math.floor(minutes % 1440 / 60);
  const rest = minutes % 60;
  return [days && plural(days, "day"), hours && plural(hours, "hour"), rest && plural(rest, "minute")].filter(Boolean).join(" ");
}

const FORMAT = {
  max_submissions_per_window: n => plural(n, "answer"),
  window_duration_seconds: humanDuration,
  points_per_new_ayah: n => plural(n, "point"),
  points_per_revision: n => plural(n, "point"),
  weak_ayah_priority_boost: n => plural(n, "minute"),
  allow_registrations: n => (n === 1 ? "on" : "off"),
  system_lock_mode: n => (n === 1 ? "on" : "off"),
};
for (const key of INTERVALS) FORMAT[key] = humanMinutes;

const fmt = (key, n) => (Number.isFinite(n) ? FORMAT[key](n) : "—");

/* ---------- DOM helper (no innerHTML, so server text is never parsed as markup) ---------- */

function h(tag, props = {}, ...children) {
  const node = document.createElement(tag);
  for (const [key, value] of Object.entries(props)) {
    if (value === undefined || value === null || value === false) continue;
    if (key === "class") node.className = value;
    else node.setAttribute(key, value === true ? "" : String(value));
  }
  for (const child of children.flat()) {
    if (child === undefined || child === null || child === false) continue;
    node.append(child instanceof Node ? child : String(child));
  }
  return node;
}

/* ---------- State ---------- */

let admin = null;  // { username, token }
let saved = null;  // the values the server confirmed, as numbers
let timer = null;
let busy = false;
let refreshing = false;
let connected = false;
let generation = 0;
let activeSection = "overview";
const GROUPS = {
  overview: [],
  snapshots: [],
  quiz: ["max_submissions_per_window", "window_duration_seconds", "points_per_new_ayah", "points_per_revision"],
  revision: [...INTERVALS, "weak_ayah_priority_boost"],
  system: ACCESS_KEYS
};
const TITLES = {
  snapshots: ["Progress snapshots", "Review compressed backups and restore student learning state."],
  overview: ["Dashboard overview", "Monitor learning activity and manage platform rules."],
  quiz: ["Quiz & rewards", "Set the quiz allowance and rewards students earn."],
  revision: ["Revision rules", "Adjust the revision ladder and priority for difficult ayat."],
  system: ["System access", "Manage student registrations and maintenance mode."]
};
function navigate(section) {
  if (!Object.hasOwn(GROUPS, section)) return;
  activeSection = section;
  for (const panel of $$("[data-admin-panel]")) panel.hidden = panel.dataset.adminPanel !== section;
  for (const button of $$("[data-section]")) {
    if (button.dataset.section === section) button.setAttribute("aria-current", "page");
    else button.removeAttribute("aria-current");
  }
  $("admin-page-title").textContent = TITLES[section][0];
  $("admin-page-description").textContent = TITLES[section][1];
  renderSaveBar();
  if (section === "snapshots" && admin) loadAdminSnapshots();
  window.scrollTo({ top: 0, behavior: "auto" });
}
function setConnection(state) {
  connected = state === "online";
  $("live-status").classList.toggle("is-offline", state === "offline");
  $("live-status").classList.toggle("is-connecting", state === "connecting");
  $("live-text").textContent = ({ online: "Connected", offline: "Offline", connecting: "Connecting" })[state];
  renderSaveBar();
}
function renderOverview() {
  if (!saved) return;
  $("overview-ladder").replaceChildren(...INTERVALS.map((key, index) => h("li", {},
    h("span", { class: "pill" }, h("strong", {}, humanMinutes(saved[key])), h("small", {}, INTERVAL_TIMING[index])))));
  $("summary-registrations").textContent = saved.allow_registrations ? "Open" : "Closed";
  $("summary-registrations").className = saved.allow_registrations ? "summary-on" : "summary-warn";
  $("summary-lock").textContent = saved.system_lock_mode ? "Active" : "Off";
  $("summary-lock").className = saved.system_lock_mode ? "summary-warn" : "summary-on";
  $("summary-answers").textContent = saved.max_submissions_per_window;
  $("summary-window").textContent = humanDuration(saved.window_duration_seconds);
  $("summary-points").textContent = `${saved.points_per_new_ayah} / ${saved.points_per_revision} pts`;
  $("summary-boost").textContent = plural(saved.weak_ayah_priority_boost, "minute");
}

/* ---------- Reading and writing form values ---------- */

function updateIntervalBounds(key) {
  const el = $(key);
  const unit = unitFor(key);
  if (unit) {
    el.min = "1";
    el.max = String(Math.floor(MAX_INTERVAL / Number(unit.value)));
  }
}

function readValue(key) {
  const el = $(key);
  if (el.type === "checkbox") return el.checked ? 1 : 0;
  const quantity = el.value.trim() === "" ? Number.NaN : el.valueAsNumber;
  const unit = unitFor(key);
  return unit ? quantity * Number(unit.value) : quantity;
}

function writeValue(key, value) {
  const el = $(key);
  if (el.type === "checkbox") {
    el.checked = Number(value) === 1;
  } else if (unitFor(key)) {
    // Preserve the chosen unit during polling if it already represents this value.
    if (readValue(key) === value && !valueProblem(el)) return;
    const factor = value >= MIN_INTERVAL && value % 1440 === 0 ? 1440 : value >= MIN_INTERVAL && value % 60 === 0 ? 60 : 1;
    unitFor(key).value = String(factor);
    updateIntervalBounds(key);
    el.value = String(value / factor);
  } else if (el.value !== String(value)) {
    el.value = String(value);
  }
}

// Explicit validation works even while controls are temporarily disabled.
function valueProblem(el) {
  if (el.type === "checkbox") return "";
  const n = el.valueAsNumber;
  if (!Number.isFinite(n) || !Number.isInteger(n)) return "Enter a whole number.";
  if (n < Number(el.min)) return `The lowest allowed value is ${el.min}.`;
  if (n > Number(el.max)) return `The highest allowed value is ${el.max}.`;
  const unit = unitFor(el.id);
  if (unit && ![1, 60, 1440].includes(Number(unit.value))) return "Select a valid time unit.";
  return "";
}

// Compare the converted minute values, not the displayed quantities.
function fieldProblem(el) {
  const problem = valueProblem(el);
  if (problem) return problem;
  const index = INTERVALS.indexOf(el.id);
  if (index > 0) {
    const previous = INTERVALS[index - 1];
    if (!valueProblem($(previous)) && readValue(el.id) < readValue(previous)) {
      return `Step ${index + 1} must be at least as long as Step ${index} (${humanMinutes(readValue(previous))}).`;
    }
  }
  return "";
}

const isEdited = key => Boolean(saved) && readValue(key) !== saved[key];
const hasEdits = () => Boolean(saved) && SETTINGS.some(isEdited);

function noteText(key) {
  const parts = [`Default ${fmt(key, DEFAULTS[key])}`];
  if (saved && saved[key] !== DEFAULTS[key]) {
    parts.push(`Saved on server: ${fmt(key, saved[key])}`);
  }
  return parts.join(" · ");
}

/* ---------- Rendering ---------- */

function renderField(key) {
  const el = $(key);
  const row = el.closest("[data-row]");
  updateIntervalBounds(key);
  const unit = unitFor(key);
  if (unit) unit.disabled = busy || !saved;
  const problem = fieldProblem(el);
  const edited = isEdited(key);
  const value = el.valueAsNumber;
  el.disabled = busy || !saved;

  el.setAttribute("aria-invalid", String(Boolean(problem)));

  if (row) {
    row.classList.toggle("is-invalid", Boolean(problem));
    row.classList.toggle("is-changed", edited && !problem);
    row.querySelector("[data-error]")?.replaceChildren(problem);
    row.querySelector("[data-edited]")?.toggleAttribute("hidden", !edited);

    const minus = row.querySelector('[data-dir="-1"]');
    const plus = row.querySelector('[data-dir="1"]');
    if (minus) minus.disabled = busy || !saved || (Number.isFinite(value) && value <= Number(el.min));
    if (plus) plus.disabled = busy || !saved || (Number.isFinite(value) && value >= Number(el.max));
  }

  const note = document.querySelector(`[data-note="${key}"]`);
  if (note) note.textContent = noteText(key);

  const state = document.querySelector(`[data-state="${key}"]`);
  if (state) state.textContent = el.checked ? "On" : "Off";
}

function renderLadder() {
  const items = INTERVALS.map((key, index) => h("li", {},
    h("span", { class: "pill" },
      h("strong", {}, fieldProblem($(key)) ? "Needs correction" : humanMinutes(readValue(key))),
      h("small", {}, INTERVAL_TIMING[index]))));
  $("ladder-preview").replaceChildren(...items);
}

function renderBoostExample() {
  const boost = readValue("weak_ayah_priority_boost");
  const first = readValue("interval_1_minutes");
  const minutes = !fieldProblem($("weak_ayah_priority_boost")) && !fieldProblem($("interval_1_minutes"))
    ? Math.max(MIN_INTERVAL, first - 2 * boost) : Number.NaN;
  $("boost-example").textContent = Number.isFinite(minutes)
    ? `Example: an ayah on the first step with 2 past mistakes comes back in ${humanMinutes(minutes)} (plus up to 59 seconds for minute rounding).`
    : "Example: enter valid intervals and a priority boost to preview the schedule.";
}

function renderLadderWarning() {
  if (!saved) return;
  const invalid = INTERVALS.filter((key, i) => saved[key] < MIN_INTERVAL || saved[key] > MAX_INTERVAL || (i > 0 && saved[key] < saved[INTERVALS[i - 1]]));
  $("ladder-banner").hidden = invalid.length === 0;
  if (invalid.length) $("ladder-banner-text").textContent = "The saved ladder contains an invalid or decreasing duration. Correct the highlighted steps before saving.";
}

function renderSaveBar() {
  const count = saved ? SETTINGS.filter(isEdited).length : 0;
  const problems = saved ? SETTINGS.filter(key => fieldProblem($(key))).length : 0;
  $("savebar").hidden = activeSection === "snapshots";
  $("savebar").classList.toggle("is-dirty", count > 0);
  $("savebar").classList.toggle("needs-attention", !saved || problems > 0 || !connected);
  $("savebar-title").textContent = !saved ? "Waiting for server settings" : count
    ? plural(count, "unsaved change") + (problems ? ` · ${plural(problems, "invalid field")}` : "")
    : problems ? "Saved settings need attention" : "All changes saved";
  $("save-config").disabled = busy || refreshing || !connected || !saved || count === 0;
  $("save-config").textContent = busy ? "Saving…" : "Save settings";
  $("discard").disabled = busy || !saved || count === 0;
  $("load-defaults").disabled = busy || !saved || activeSection === "system";
  for (const button of $$("[data-section]")) {
    const changed = GROUPS[button.dataset.section].some(isEdited);
    button.querySelector(".nav-change").hidden = !changed;
  }
}

function renderAll() {
  SETTINGS.forEach(renderField);
  renderLadder();
  renderBoostExample();
  renderLadderWarning();
  renderOverview();
  renderSaveBar();
}

function setMessage(text, kind = "") {
  const el = $("save-message");
  el.textContent = text;
  el.className = kind ? `save-msg is-${kind}` : "save-msg";
}

function setLoginMessage(text, kind = "") {
  const el = $("login-message");
  el.textContent = text;
  el.className = kind ? `notice ${kind}` : "notice";
}

function markUpdated() {
  const time = new Date().toLocaleTimeString([], { hour: "numeric", minute: "2-digit", second: "2-digit" });
  $("updated-at").textContent = `Updated ${time}`;
}

function showStats(stats) {
  $("stat-students").textContent = stats.students;
  $("stat-memorized").textContent = stats.memorized;
  $("stat-queue").textContent = stats.revision_queue;
  $("stat-due-now").textContent = stats.due_now ?? "—";
  $("stat-snapshots").textContent = stats.snapshots ?? "—";
}

function setBusy(on) {
  busy = on;
  renderAll();
  $("refresh-btn").disabled = on || refreshing;
}

/* ---------- API ---------- */

class ApiError extends Error {
  constructor(message, status) {
    super(message);
    this.status = status;
  }
}

async function api(path, { method = "GET", token, json, form } = {}) {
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
    response = await fetch(API + path, { method, headers, body, cache: "no-store" });
  } catch {
    throw new ApiError("Cannot reach the HifzHub server. Check your connection and try again.", 0);
  }
  const data = await response.json().catch(() => ({}));
  if (!response.ok) throw new ApiError(data.error || `Request failed (${response.status}).`, response.status);
  return data;
}

function handleError(error) {
  if (error.status === 401) {
    signOut("Your session has ended. Please sign in again.", "error");
    return;
  }
  if (error.status === 403) {
    signOut("This account is not an admin.", "error");
    return;
  }
  setMessage(error.message || "Something went wrong. Please try again.", "error");
}

/* ---------- Sign in and out ---------- */

function signIn(session) {
  generation++;
  admin = session;
  try { sessionStorage.setItem(ADMIN_KEY, JSON.stringify(session)); } catch { }
  $("admin-whoami").textContent = session.username;
  $("admin-whoami").title = session.username;
  $("admin-avatar").textContent = Array.from(session.username)[0]?.toUpperCase() || "A";
  $("admin-session-controls").hidden = false;
  $("login-view").hidden = true;
  $("admin-header").hidden = false;
  $("admin-main").hidden = false;
  $("admin-skip").hidden = false;
  $("admin-view").hidden = false;

  navigate("overview");
  setConnection("connecting");
  renderAll();
  refresh();
  clearInterval(timer);
  timer = setInterval(() => { if (!document.hidden) refresh(); }, REFRESH_MS);
}

function signOut(message = "", kind = "") {
  generation++;
  clearInterval(timer);
  timer = null;
  admin = null;
  refreshing = false;
  connected = false;
  saved = null;
  busy = false;
  try { sessionStorage.removeItem(ADMIN_KEY); } catch { }
  $("admin-session-controls").hidden = true;
  $("admin-whoami").textContent = "";
  $("admin-whoami").removeAttribute("title");
  $("admin-avatar").textContent = "A";
  $("admin-view").hidden = true;
  $("admin-header").hidden = true;
  $("admin-main").hidden = true;
  $("admin-skip").hidden = true;
  $("login-view").hidden = false;
  $("admin-login").reset();
  for (const id of ["stat-students", "stat-memorized", "stat-queue", "stat-due-now", "stat-snapshots", "summary-registrations", "summary-lock", "summary-answers", "summary-window", "summary-points", "summary-boost"]) $(id).textContent = "—";
  $("admin-snapshot-list").replaceChildren();
  $("admin-snapshot-message").textContent = "";
  ++adminSnapshotSeq;
  $("overview-ladder").replaceChildren();
  $("updated-at").textContent = "";
  $("lock-banner").hidden = true;
  $("ladder-banner").hidden = true;
  setMessage("");
  setLoginMessage(message, kind);
  $("admin-username").focus({ preventScroll: true });
  window.scrollTo(0, 0);
}

$("admin-username").addEventListener("keydown", event => {
  if (event.key !== "Enter" || event.isComposing || event.keyCode === 229 || event.ctrlKey || event.altKey || event.metaKey) return;
  event.preventDefault();
  if ($("admin-submit").disabled) return;
  if (!$("admin-username").value.trim()) {
    setLoginMessage("Enter your username.", "error");
    return;
  }
  $("admin-password").focus();
});

$("admin-login").addEventListener("submit", async event => {
  event.preventDefault();
  if ($("admin-submit").disabled) return;
  const username = $("admin-username").value.trim();
  const password = $("admin-password").value;
  if (!username || !password) {
    setLoginMessage("Enter your username and password.", "error");
    $(username ? "admin-password" : "admin-username").focus();
    return;
  }

  const button = $("admin-submit");
  button.disabled = true;
  setLoginMessage("Signing in…");
  try {
    const data = await api("/admin/login", { method: "POST", json: { username, password } });
    if (!data.is_admin) {
      setLoginMessage("Invalid username or password.", "error");
      api("/logout", { method: "POST", token: data.token }).catch(() => { });
      return;
    }
    $("admin-password").value = "";
    setLoginMessage("");
    signIn({ username, token: data.token });
  } catch (error) {
    setLoginMessage(error.message, "error");
  } finally {
    button.disabled = false;
  }
});

$("admin-logout").addEventListener("click", () => {
  if (busy) return;
  if (hasEdits() && !window.confirm("You have unsaved changes. Sign out anyway?")) return;
  const token = admin?.token;
  signOut("You have signed out.");
  if (token) api("/logout", { method: "POST", token }).catch(() => { });
});

/* ---------- Loading and saving ---------- */

// Takes the server's values. Edits in progress are kept, not overwritten.
function adoptServer(config) {
  const next = Object.fromEntries(SETTINGS.map(key => {
    if (config?.[key] == null || !Number.isInteger(Number(config[key]))) throw new Error("Server returned invalid or outdated configuration. Rebuild the updated C++ backend and restart it.");
    return [key, Number(config[key])];
  }));
  const edited = SETTINGS.filter(isEdited);
  if (saved && edited.some(key => next[key] !== saved[key])) {
    setMessage("Another admin changed a setting you are editing. Your draft was kept; review the saved values before saving.", "error");
  }
  for (const key of SETTINGS) if (!edited.includes(key)) writeValue(key, next[key]);
  saved = next;
  renderAll();
}

async function refresh() {
  if (!admin || busy || refreshing) return;
  const current = generation;
  refreshing = true;
  $("refresh-btn").disabled = true;
  renderSaveBar();
  try {
    const { config, stats } = await api("/admin/config", { token: admin.token });
    if (current !== generation) return;
    adoptServer(config);
    showStats(stats);
    $("lock-banner").hidden = Number(config.system_lock_mode) !== 1;
    if (!connected) setMessage("");
    setConnection("online");
    markUpdated();
  } catch (error) {
    if (current !== generation) return;
    setConnection("offline");
    handleError(error);
  } finally {
    if (current === generation) {
      refreshing = false;
      $("refresh-btn").disabled = busy;
      renderSaveBar();
    }
  }
}

// Checks every field. Focuses the first problem and explains it.
function validateForm() {
  renderAll();
  const first = SETTINGS.map(key => $(key)).find(el => fieldProblem(el));
  if (!first) return true;

  navigate(GROUPS.revision.includes(first.id) ? "revision" : "quiz");
  setMessage("Fix the highlighted field, then save again.", "error");
  const row = first.closest("[data-row]") ?? first;
  row.scrollIntoView({ block: "center", behavior: reduceMotion ? "auto" : "smooth" });
  first.focus({ preventScroll: true });
  return false;
}

async function save() {
  if (!admin || busy || refreshing || !connected || !hasEdits()) return;
  if (!validateForm()) return;
  const draft = Object.fromEntries(SETTINGS.map(key => [key, readValue(key)]));
  const edited = SETTINGS.filter(isEdited);
  if (draft.system_lock_mode === 1 && saved.system_lock_mode !== 1 && !window.confirm("Enable maintenance mode? Student progress changes will be restricted.")) return;
  const current = generation;
  setBusy(true);
  setMessage("Saving…");
  try {
    const latest = (await api("/admin/config", { token: admin.token })).config;
    if (current !== generation) return;
    if (edited.some(key => Number(latest[key]) !== saved[key])) {
      adoptServer(latest);
      setMessage("Another session changed your edited settings. Review the new saved values and save again if intended.", "error");
      return;
    }
    const values = Object.fromEntries(SETTINGS.map(key => [key, edited.includes(key) ? draft[key] : Number(latest[key])]));
    await api("/admin/config", { method: "PUT", token: admin.token, form: values });
    if (current !== generation) return;
    saved = values;
    SETTINGS.forEach(key => writeValue(key, saved[key]));
    $("lock-banner").hidden = !saved.system_lock_mode;
    setMessage("Saved. New rules are active.", "success");
  } catch (error) {
    if (current === generation) handleError(error);
  } finally {
    if (current === generation) setBusy(false);
  }
  if (current === generation) await refresh();
}

/* ---------- Form interaction ---------- */

// Each form change re-checks the fields, the timeline and the save bar.
$("config-form").addEventListener("input", renderAll);
$("config-form").addEventListener("change", renderAll);
$("config-form").addEventListener("submit", event => {
  event.preventDefault();
  save();
});

// + and − buttons: step by the field's increment and stay inside its limits.
$("config-form").addEventListener("click", event => {
  const button = event.target.closest("[data-target][data-dir]");
  if (!button || button.disabled) return;

  const key = button.dataset.target;
  const el = $(key);
  const current = el.valueAsNumber;
  const factor = Number(unitFor(key)?.value ?? 1);
  const base = Number.isFinite(current) ? current : Math.max(1, Math.ceil((saved?.[key] ?? DEFAULTS[key]) / factor));
  const step = Number(el.dataset.inc ?? 1) * Number(button.dataset.dir);
  const next = Math.min(Number(el.max), Math.max(Number(el.min), base + step));

  el.value = String(next);
  renderAll();
});

$("load-defaults").addEventListener("click", () => {
  if (!saved || busy || activeSection === "system") return;
  const keys = activeSection === "overview" ? TUNING_KEYS : GROUPS[activeSection];
  keys.forEach(key => writeValue(key, DEFAULTS[key]));
  renderAll();
  setMessage("Default values loaded. Review them, then save.");
});

$("discard").addEventListener("click", () => {
  if (!saved || busy) return;
  SETTINGS.forEach(key => writeValue(key, saved[key]));
  renderAll();
  setMessage("Unsaved changes were discarded.");
});

$("refresh-btn").addEventListener("click", async () => {
  await refresh();
});

/* ---------- Keyboard and safety ---------- */

// Ctrl+S (or ⌘S) saves while the admin is signed in
document.addEventListener("keydown", event => {
  if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === "s" && admin) {
    event.preventDefault();
    save();
  }
});

// Warns before leaving the page with unsaved changes
window.addEventListener("beforeunload", event => {
  if (admin && hasEdits()) {
    event.preventDefault();
    event.returnValue = "";
  }
});

for (const button of $$('[data-section], [data-open]')) {
  button.addEventListener("click", () => navigate(button.dataset.section || button.dataset.open));
}
navigate("overview");

/* ---------- Snapshot management ---------- */
let adminSnapshotSeq = 0;
async function loadAdminSnapshots() {
  const session = admin, seq = ++adminSnapshotSeq;
  if (!session) return;
  const msg = $("admin-snapshot-message");
  const current = () => admin === session && seq === adminSnapshotSeq;
  try {
    const { snapshots } = await api("/snapshots", { token: session.token });
    if (!current()) return;
    $("admin-snapshot-list").replaceChildren(...(snapshots.length ? snapshots.map(s => {
      const saving = Math.round(100 * (1 - s.stored_bytes / s.original_bytes));
      const button = h("button", { class: "btn btn-ghost", type: "button" }, "Restore snapshot");
      button.addEventListener("click", async () => {
        if (admin !== session || !window.confirm(`Restore snapshot #${s.snapshot_id} for ${s.username}? This replaces their progress and points, but keeps current quiz allowance and history.`)) return;
        button.disabled = true;
        try {
          await api(`/snapshots/${s.snapshot_id}/restore`, { method: "POST", token: session.token });
          if (admin !== session) return;
          msg.textContent = `Snapshot #${s.snapshot_id} restored for ${s.username}.`;
          await refresh();
          await loadAdminSnapshots();
        } catch (error) {
          if (admin === session) {
            if (error.status === 401) handleError(error);
            else msg.textContent = error.message;
          }
        } finally { button.disabled = false; }
      });
      return h("article", { class: "card snapshot-card" },
        h("div", { class: "snapshot-heading" }, h("h3", {}, `Snapshot #${s.snapshot_id}`), h("span", { class: "muted small" }, new Date(s.timestamp * 1000).toLocaleString())),
        h("strong", {}, s.username),
        h("div", { class: "snapshot-metrics" }, ...[["Memorized", s.memorized], ["Forgotten", s.forgotten], ["Points", s.points]].map(([label, value]) => h("div", {}, h("span", { class: "muted small" }, label), h("strong", {}, value)))),
        h("div", { class: "snapshot-storage" }, h("strong", {}, saving >= 0 ? `${saving}% storage saved` : `${-saving}% larger with metadata`), h("p", { class: "muted small" }, `${s.original_bytes} B original · ${s.encoded_bytes} B encoded · ${s.stored_bytes} B stored incl. metadata & index`)), button);
    }) : [h("article", { class: "card" }, h("h3", {}, "No snapshots saved"), h("p", { class: "muted small" }, "Student backups will appear here."))]));
  } catch (error) {
    if (current()) {
      if (error.status === 401 || error.status === 403) handleError(error);
      else msg.textContent = error.message;
    }
  }
}
$("admin-snapshot-refresh").addEventListener("click", loadAdminSnapshots);

/* ---------- Start-up ---------- */

try {
  const stored = JSON.parse(sessionStorage.getItem(ADMIN_KEY));
  if (stored?.token) signIn(stored);
} catch {
  try { sessionStorage.removeItem(ADMIN_KEY); } catch { }
}