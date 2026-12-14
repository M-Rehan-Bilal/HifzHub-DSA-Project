"use strict";

const byId = id => document.getElementById(id);
const API_BASE = document.querySelector('meta[name="hifzhub-api"]').content.replace(/\/$/, "");
const authMessage = byId("auth-message");
const dashboardMessage = byId("dashboard-message");
const surahSelect = byId("surah-select");
const ayahContainer = byId("ayah-container");
const leaderboardList = byId("leaderboard-list");

let authMode = "login";
let session = null;
let dashboardBusy = false;
let currentSurah = null; // { number, name } of the Surah on screen
let quizAyahId = null;   // ayah whose quiz is open

// Builds the revision card (quiz and undo) above the ayah list.
function buildRevisionCard() {
    const card = document.createElement("section");
    card.className = "content-card";
    card.innerHTML = `
        <div class="section-heading"><h2>Revision</h2></div>
        <div class="surah-controls">
            <button id="next-revision-btn" class="primary-btn" type="button">Get Next Revision</button>
            <button id="undo-btn" class="primary-btn" type="button">Undo Last Change</button>
        </div>
        <form id="quiz-form" hidden>
            <p id="quiz-text" class="ayah-text" dir="rtl" lang="ar"></p>
            <label for="quiz-answer">Type the missing word</label>
            <div class="surah-controls">
                <input id="quiz-answer" type="text" dir="rtl" lang="ar" autocomplete="off" required>
                <button class="primary-btn" type="submit">Check Answer</button>
            </div>
        </form>
        <p id="revision-message" class="message" role="status"></p>`;
    byId("ayah-list").before(card);
}
buildRevisionCard();

const nextRevisionBtn = byId("next-revision-btn");
const undoBtn = byId("undo-btn");
const quizForm = byId("quiz-form");
const quizText = byId("quiz-text");
const quizInput = byId("quiz-answer");
const revisionMessage = byId("revision-message");
quizInput.style.cssText = "flex:1;padding:12px;font-size:15px;";

async function apiRequest(path, { method = "GET", body, form, token } = {}) {
    const headers = {};
    let payload;
    if (form) {
        headers["Content-Type"] = "application/x-www-form-urlencoded";
        payload = new URLSearchParams(form).toString();
    } else if (body !== undefined) {
        headers["Content-Type"] = "application/json";
        payload = JSON.stringify(body);
    }
    if (token) headers.Authorization = "Bearer " + token;

    let response;
    try {
        response = await fetch(API_BASE + path, { method, headers, body: payload });
    } catch {
        throw new Error("Could not reach the HifzHub server.");
    }

    const result = await response.json().catch(() => ({}));
    if (!response.ok) {
        const error = new Error(result.error || "The request failed.");
        error.status = response.status;
        throw error;
    }
    return result;
}

function showAuthForm(mode) {
    authMode = mode;
    const login = mode === "login";
    byId("login-tab").classList.toggle("active", login);
    byId("signup-tab").classList.toggle("active", !login);
    byId("login-tab").setAttribute("aria-pressed", login);
    byId("signup-tab").setAttribute("aria-pressed", !login);
    byId("auth-submit").textContent = login ? "Login" : "Create Account";
    byId("password").autocomplete = login ? "current-password" : "new-password";
    authMessage.textContent = "";
}

function resetRevision() {
    quizAyahId = null;
    quizForm.hidden = true;
    quizText.textContent = "";
    quizInput.value = "";
    revisionMessage.textContent = "";
}

function clearSession(message = "") {
    session = null;
    currentSurah = null;
    setDashboardBusy(false);
    sessionStorage.removeItem("hifzhub-session");
    resetRevision();
    byId("dashboard-screen").classList.add("hidden");
    byId("auth-screen").classList.remove("hidden");
    byId("auth-form").reset();
    byId("ayah-list").classList.add("hidden");
    ayahContainer.replaceChildren();
    leaderboardList.replaceChildren();
    surahSelect.value = "";
    showAuthForm("login");
    authMessage.textContent = message;
    byId("username").focus();
}

function showDashboard(account) {
    session = account;
    byId("memorized-count").textContent = "–";
    byId("forgotten-count").textContent = "–";
    byId("not-memorized-count").textContent = "–";
    sessionStorage.setItem("hifzhub-session", JSON.stringify(account));
    dashboardMessage.textContent = "";
    byId("welcome-user").textContent = "Welcome, " + account.username;
    resetRevision();
    byId("auth-screen").classList.add("hidden");
    byId("dashboard-screen").classList.remove("hidden");
    surahSelect.focus();
}

function setDashboardBusy(busy) {
    dashboardBusy = busy;
    byId("load-surah-btn").disabled = busy;
    surahSelect.disabled = busy;
    nextRevisionBtn.disabled = busy;
    undoBtn.disabled = busy;
    for (const button of ayahContainer.querySelectorAll("button")) {
        button.disabled = busy;
    }
}

async function dashboardAction(action) {
    if (!session || dashboardBusy) return;
    const token = session.token;
    setDashboardBusy(true);
    dashboardMessage.textContent = "";
    try {
        await action(token);
    } catch (error) {
        if (session?.token !== token) return;
        if (error.status === 401) {
            clearSession("Your session ended. Please log in again.");
        } else {
            dashboardMessage.textContent = error.message;
        }
    } finally {
        if (session?.token === token) setDashboardBusy(false);
    }
}

async function readLeaderboard(token) {
    const result = await apiRequest("/leaderboard", { token });
    if (session?.token !== token) return;

    leaderboardList.replaceChildren(...result.leaders.map(row => {
        const item = document.createElement("li");
        item.textContent = `${row.username}: ${row.points} points`;
        return item;
    }));
}

async function readProgress(token) {
    const result = await apiRequest("/progress", { token });
    if (session?.token !== token) return;
    byId("memorized-count").textContent = result.memorized;
    byId("forgotten-count").textContent = result.forgotten;
    byId("not-memorized-count").textContent = result.not_memorized;
    await readLeaderboard(token);
}

async function loadSurah(token, surah) {
    const result = await apiRequest(`/surahs/${surah.number}/ayahs?sort=number`, { token });
    if (session?.token !== token) return;
    currentSurah = surah;
    byId("surah-heading").textContent = surah.name;
    renderAyahs(result.ayahs);
    byId("ayah-list").classList.remove("hidden");
}

async function refreshDashboard(token) {
    await readProgress(token);
    if (currentSurah && session?.token === token) {
        await loadSurah(token, currentSurah);
    }
}

async function showNextRevision(token) {
    const result = await apiRequest("/revisions/next", { token });
    if (session?.token !== token) return;

    resetRevision();
    if (!result.revision) {
        revisionMessage.textContent = result.message;
        return;
    }

    const { id, surah, ayah_number, masked_text } = result.revision;
    quizAyahId = id;
    quizText.textContent = masked_text;
    quizForm.hidden = false;
    revisionMessage.textContent = `Surah ${surah}, ayah ${ayah_number}`;
    quizInput.focus();
}

byId("login-tab").addEventListener("click", () => showAuthForm("login"));
byId("signup-tab").addEventListener("click", () => showAuthForm("signup"));

byId("auth-form").addEventListener("submit", async event => {
    event.preventDefault();
    const username = byId("username").value.trim();
    const password = byId("password").value;
    if (!username || new TextEncoder().encode(username).length > 23) {
        authMessage.textContent = "Use a username between 1 and 23 bytes.";
        return;
    }

    const controls = ["auth-submit", "login-tab", "signup-tab"].map(byId);
    controls.forEach(control => { control.disabled = true; });
    authMessage.textContent = "Please wait…";
    try {
        const result = await apiRequest("/" + authMode, {
            method: "POST", body: { username, password }
        });
        byId("password").value = "";
        showDashboard({ username, token: result.token });
        await dashboardAction(readProgress);
    } catch (error) {
        authMessage.textContent = error.message;
    } finally {
        controls.forEach(control => { control.disabled = false; });
    }
});

function renderAyahs(ayahs) {
    const cards = ayahs.map(ayah => {
        const card = document.createElement("article");
        card.className = "ayah-card";

        const number = document.createElement("h3");
        number.className = "ayah-number";
        number.textContent = "Ayah " + ayah.ayah_number;

        const text = document.createElement("p");
        text.className = "ayah-text";
        text.dir = "rtl";
        text.lang = "ar";
        text.textContent = ayah.text;

        const bottom = document.createElement("div");
        bottom.className = "ayah-bottom";
        const status = document.createElement("span");
        const due = document.createElement("span");
        due.className = "due-date";
        bottom.append(status, due);
        displayProgress(ayah);

        if (ayah.status !== "Memorized") {
            const button = document.createElement("button");
            button.type = "button";
            button.className = "primary-btn";
            button.textContent = "Mark as Memorized";
            button.setAttribute("aria-label", "Mark ayah " + ayah.ayah_number + " as memorized");
            button.addEventListener("click", () => dashboardAction(async token => {
                const result = await apiRequest(`/ayahs/${ayah.id}/memorize`, { method: "POST", token });
                if (session?.token !== token) return;

                displayProgress(result);
                button.remove();
                status.tabIndex = -1;
                status.focus();
                dashboardMessage.textContent = "Ayah " + ayah.ayah_number + " marked as Memorized.";
                await readProgress(token);
            }));
            bottom.append(button);
        }

        card.append(number, text, bottom);
        return card;

        function displayProgress(progress) {
            status.textContent = progress.status;
            status.className = "status " + progress.status.toLowerCase().replaceAll(" ", "-");
            due.textContent = progress.due_minutes
                ? "Due " + new Date(progress.due_minutes * 60000).toLocaleString()
                : "";
            due.hidden = !progress.due_minutes;
        }
    });

    ayahContainer.replaceChildren(...cards);
}

byId("surah-form").addEventListener("submit", event => {
    event.preventDefault();
    const surah = { number: surahSelect.value, name: surahSelect.selectedOptions[0].textContent };
    dashboardAction(async token => {
        await loadSurah(token, surah);
        if (session?.token === token) byId("surah-heading").focus();
    });
});

nextRevisionBtn.addEventListener("click", () => dashboardAction(showNextRevision));

undoBtn.addEventListener("click", () => dashboardAction(async token => {
    await apiRequest("/undo", { method: "POST", token });
    if (session?.token !== token) return;
    dashboardMessage.textContent = "Last change undone.";
    await refreshDashboard(token);
}));

quizForm.addEventListener("submit", event => {
    event.preventDefault();
    const answer = quizInput.value.trim();
    if (!answer || quizAyahId === null) return;
    const ayahId = quizAyahId;

    dashboardAction(async token => {
        const result = await apiRequest(`/revisions/${ayahId}/answer`, {
            method: "POST", form: { answer }, token
        });
        if (session?.token !== token) return;
        resetRevision();
        revisionMessage.textContent =
            `${result.message} Quiz answers left: ${result.submissions_left}.`;
        await refreshDashboard(token);
    });
});

byId("logout-btn").addEventListener("click", async () => {
    if (!session) return;
    const token = session.token;
    clearSession();
    try {
        await apiRequest("/logout", { method: "POST", token });
    } catch (error) {
        if (!session) authMessage.textContent = error.message;
    }
});

try {
    const saved = JSON.parse(sessionStorage.getItem("hifzhub-session"));
    if (saved?.username && saved?.token) {
        showDashboard(saved);
        dashboardAction(readProgress);
    }
} catch {
    clearSession();
}