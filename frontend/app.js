"use strict";

const byId = id => document.getElementById(id);
const API_BASE = document.querySelector('meta[name="hifzhub-api"]').content.replace(/\/$/, "");
const authMessage = byId("auth-message");
const dashboardMessage = byId("dashboard-message");
const surahSelect = byId("surah-select");
const ayahContainer = byId("ayah-container");

let authMode = "login";
let session = null;
let dashboardBusy = false;

async function apiRequest(path, { method = "GET", body, token } = {}) {
    const headers = {};
    if (body !== undefined) headers["Content-Type"] = "application/json";
    if (token) headers.Authorization = "Bearer " + token;

    let response;
    try {
        response = await fetch(API_BASE + path, {
            method, headers, body: body === undefined ? undefined : JSON.stringify(body)
        });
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

function clearSession(message = "") {
    session = null;
    setDashboardBusy(false);
    sessionStorage.removeItem("hifzhub-session");
    byId("dashboard-screen").classList.add("hidden");
    byId("auth-screen").classList.remove("hidden");
    byId("auth-form").reset();
    byId("ayah-list").classList.add("hidden");
    ayahContainer.replaceChildren();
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
    byId("auth-screen").classList.add("hidden");
    byId("dashboard-screen").classList.remove("hidden");
    surahSelect.focus();
}

function setDashboardBusy(busy) {
    dashboardBusy = busy;
    byId("load-surah-btn").disabled = busy;
    surahSelect.disabled = busy;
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

async function readProgress(token) {
    const result = await apiRequest("/progress", { token });
    if (session?.token !== token) return;
    byId("memorized-count").textContent = result.memorized;
    byId("forgotten-count").textContent = result.forgotten;
    byId("not-memorized-count").textContent = result.not_memorized;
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
                ? "First revision due " + new Date(progress.due_minutes * 60000).toLocaleString()
                : "";
            due.hidden = !progress.due_minutes;
        }
    });

    ayahContainer.replaceChildren(...cards);
}

byId("surah-form").addEventListener("submit", event => {
    event.preventDefault();
    const number = surahSelect.value;
    const name = surahSelect.selectedOptions[0].textContent;
    dashboardAction(async token => {
        const result = await apiRequest(`/surahs/${number}/ayahs?sort=number`, { token });
        if (session?.token !== token) return;

        byId("surah-heading").textContent = name;
        renderAyahs(result.ayahs);
        byId("ayah-list").classList.remove("hidden");
        byId("surah-heading").focus();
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
