
const API_BASE = "http://localhost:8080";

// Current authentication state
let currentToken = null;
let currentUsername = null;

let authMode = "login";


// ======================================
// 1. HELPER FUNCTION FOR API REQUESTS
// ======================================

async function apiRequest(path, method = "GET", body = null) {

    const headers = {
        "Content-Type": "application/json"
    };

    if (currentToken) {
        headers["Authorization"] = "Bearer " + currentToken;
    }

    const options = {
        method: method,
        headers: headers
    };

    if (body !== null) {
        options.body = JSON.stringify(body);
    }

    const response = await fetch(API_BASE + path, options);

    const data = await response.json();

    if (!response.ok || data.success === false) {
        throw new Error(data.message || "Request failed.");
    }

    return data;
}


// ======================================
// 2. SWITCH LOGIN / SIGNUP
// ======================================

function showAuthForm(mode) {

    authMode = mode;

    const loginTab = document.getElementById("login-tab");
    const signupTab = document.getElementById("signup-tab");
    const submitButton = document.getElementById("auth-submit");

    loginTab.classList.toggle("active", mode === "login");
    signupTab.classList.toggle("active", mode === "signup");

    submitButton.textContent =
        mode === "login" ? "Login" : "Create Account";

    document.getElementById("auth-message").textContent = "";
}


// ======================================
// 3. SIGNUP AND LOGIN
// ======================================

document.getElementById("auth-form")
.addEventListener("submit", async function(event) {

    event.preventDefault();

    const username =
        document.getElementById("username").value.trim();

    const password =
        document.getElementById("password").value;

    const message =
        document.getElementById("auth-message");

    const submitButton =
        document.getElementById("auth-submit");

    if (!username || !password) {
        message.textContent = "Enter both username and password.";
        return;
    }

    submitButton.disabled = true;
    message.textContent = "Please wait...";

    try {

        if (authMode === "signup") {

            const result = await apiRequest(
                "/signup",
                "POST",
                {
                    username: username,
                    password: password
                }
            );

            message.textContent =
                result.message || "Account created. Please log in.";

            // Switch to login after successful registration
            showAuthForm("login");

            document.getElementById("username").value = username;
            document.getElementById("password").value = "";

        } else {

            const result = await apiRequest(
                "/login",
                "POST",
                {
                    username: username,
                    password: password
                }
            );

            currentToken = result.token;
            currentUsername = result.username || username;

            sessionStorage.setItem("token", currentToken);
            sessionStorage.setItem("username", currentUsername);

            showDashboard();

        }

    } catch (error) {

        message.textContent = error.message;

    } finally {

        submitButton.disabled = false;

    }

});


// ======================================
// 4. SHOW DASHBOARD
// ======================================

function showDashboard() {

    document.getElementById("auth-screen")
        .classList.add("hidden");

    document.getElementById("dashboard-screen")
        .classList.remove("hidden");

    document.getElementById("welcome-user")
        .textContent = "Welcome, " + currentUsername;

}


// ======================================
// 5. LOAD A SURAH
// ======================================

document.getElementById("load-surah-btn")
.addEventListener("click", loadSurah);


async function loadSurah() {

    const surahNumber =
        document.getElementById("surah-select").value;

    const container =
        document.getElementById("ayah-container");

    const heading =
        document.getElementById("surah-heading");

    if (!surahNumber) {
        alert("Please select a Surah first.");
        return;
    }

    container.textContent = "Loading ayat...";

    try {

        const result = await apiRequest(
            `/surahs/${surahNumber}/ayahs?sort=number`
        );

        heading.textContent =
            result.surah_name || "Selected Surah";

        renderAyahs(result.ayahs);

        updateStatistics(result.ayahs);

    } catch (error) {

        container.textContent = error.message;

    }

}


// ======================================
// 6. DISPLAY AYAH CARDS
// ======================================

function renderAyahs(ayahs) {

    const container =
        document.getElementById("ayah-container");

    container.replaceChildren();

    if (!ayahs || ayahs.length === 0) {

        container.textContent = "No ayat found.";

        return;
    }

    ayahs.forEach(ayah => {

        const card = document.createElement("div");
        card.className = "ayah-card";

        // Ayah number
        const top = document.createElement("div");
        top.className = "ayah-top";

        const number = document.createElement("span");
        number.className = "ayah-number";
        number.textContent = "Ayah " + ayah.ayah_number;

        top.appendChild(number);

        // Arabic text
        const text = document.createElement("p");
        text.className = "ayah-text";
        text.dir = "rtl";
        text.lang = "ar";
        text.textContent = ayah.text;

        // Bottom section
        const bottom = document.createElement("div");
        bottom.className = "ayah-bottom";

        const status = document.createElement("span");
        status.className = "status";

        updateStatusAppearance(status, ayah.status);

        bottom.appendChild(status);

        // Memorization button
        if (ayah.status !== "Memorized") {

            const button = document.createElement("button");

            button.className = "primary-btn";
            button.textContent = "Mark as Memorized";

            button.addEventListener("click", function() {
                markAsMemorized(ayah.id, button);
            });

            bottom.appendChild(button);
        }

        card.appendChild(top);
        card.appendChild(text);
        card.appendChild(bottom);

        container.appendChild(card);

    });

}


// ======================================
// 7. UPDATE STATUS APPEARANCE
// ======================================

function updateStatusAppearance(element, status) {

    element.textContent = status;

    element.className = "status";

    if (status === "Memorized") {

        element.classList.add("memorized");

    } else if (status === "Forgotten") {

        element.classList.add("forgotten");

    } else {

        element.classList.add("not-memorized");

    }

}


// ======================================
// 8. MARK AYAH AS MEMORIZED
// ======================================

async function markAsMemorized(ayahId, button) {

    button.disabled = true;
    button.textContent = "Saving...";

    try {

        await apiRequest(
            `/ayahs/${ayahId}/memorize`,
            "POST",
            {}
        );

        document.getElementById("dashboard-message")
            .textContent = "Ayah successfully marked as Memorized!";

        // Reload from backend to display actual saved status
        await loadSurah();

    } catch (error) {

        document.getElementById("dashboard-message")
            .textContent = error.message;

        button.disabled = false;
        button.textContent = "Mark as Memorized";

    }

}


// ======================================
// 9. UPDATE SURAH STATISTICS
// ======================================

function updateStatistics(ayahs) {

    let memorized = 0;
    let forgotten = 0;
    let notMemorized = 0;

    ayahs.forEach(ayah => {

        if (ayah.status === "Memorized") {

            memorized++;

        } else if (ayah.status === "Forgotten") {

            forgotten++;

        } else {

            notMemorized++;

        }

    });

    document.getElementById("memorized-count")
        .textContent = memorized;

    document.getElementById("forgotten-count")
        .textContent = forgotten;

    document.getElementById("not-memorized-count")
        .textContent = notMemorized;

}


// ======================================
// 10. LOGOUT
// ======================================

document.getElementById("logout-btn")
.addEventListener("click", function() {

    currentToken = null;
    currentUsername = null;

    sessionStorage.removeItem("token");
    sessionStorage.removeItem("username");

    document.getElementById("dashboard-screen")
        .classList.add("hidden");

    document.getElementById("auth-screen")
        .classList.remove("hidden");

    document.getElementById("auth-form").reset();

    showAuthForm("login");

});


// ======================================
// 11. RESTORE SESSION ON PAGE REFRESH
// ======================================

window.addEventListener("DOMContentLoaded", function() {

    const savedToken = sessionStorage.getItem("token");
    const savedUsername = sessionStorage.getItem("username");

    if (savedToken && savedUsername) {

        currentToken = savedToken;
        currentUsername = savedUsername;

        showDashboard();

    }

});