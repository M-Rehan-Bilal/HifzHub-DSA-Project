"use strict";

const byId = id => document.getElementById(id);
const API_BASE = document.querySelector('meta[name="hifzhub-api"]').content.replace(/\/$/, "");
const loginMessage = byId("login-message");
const configMessage = byId("config-message");
const configForm = byId("config-form");

let token = null;
let refreshTimer = null;

async function api(path, { method = "GET", json, form } = {}) {
    const headers = {};
    let body;
    if (json !== undefined) {
        headers["Content-Type"] = "application/json";
        body = JSON.stringify(json);
    }
    if (form) {
        headers["Content-Type"] = "application/x-www-form-urlencoded";
        body = new URLSearchParams(form).toString();
    }
    if (token) headers.Authorization = "Bearer " + token;

    let response;
    try {
        response = await fetch(API_BASE + path, { method, headers, body });
    } catch {
        throw new Error("Could not reach the HifzHub server.");
    }

    const result = await response.json().catch(() => ({}));
    if (!response.ok) throw new Error(result.error || "The request failed.");
    return result;
}

function showStats(stats) {
    byId("stat-students").textContent = stats.students;
    byId("stat-memorized").textContent = stats.memorized;
    byId("stat-queue").textContent = stats.revision_queue;
    byId("stat-snapshots").textContent = stats.snapshots;
}

function showConfig(config) {
    for (const [key, value] of Object.entries(config)) {
        const input = byId(key);
        if (input) input.value = value;
    }
}

// Refreshes the live view. The form is only filled when asked, so a half-typed edit is not overwritten.
async function loadPanel(fillForm) {
    const data = await api("/admin/config");
    showStats(data.stats);
    if (fillForm) showConfig(data.config);
}

byId("login-form").addEventListener("submit", async event => {
    event.preventDefault();
    try {
        const result = await api("/login", {
            method: "POST",
            json: {
                username: byId("admin-username").value.trim(),
                password: byId("admin-password").value
            }
        });
        if (!result.is_admin) throw new Error("This account is not an admin.");

        token = result.token;
        byId("login-panel").classList.add("hidden");
        byId("panel").classList.remove("hidden");
        await loadPanel(true);

        refreshTimer = setInterval(() => {
            loadPanel(false).catch(error => { configMessage.textContent = error.message; });
        }, 5000);
    } catch (error) {
        loginMessage.textContent = error.message;
    }
});

configForm.addEventListener("submit", async event => {
    event.preventDefault();
    configMessage.textContent = "Saving…";
    try {
        await api("/admin/config", { method: "PUT", form: new FormData(configForm) });
        configMessage.textContent = "Saved. The new settings apply to the next request.";
        await loadPanel(true);
    } catch (error) {
        configMessage.textContent = error.message;
    }
});