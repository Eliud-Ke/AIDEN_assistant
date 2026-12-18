import { useEffect, useRef, useState } from "react";
import { getCurrentWindow } from "@tauri-apps/api/window";
import { invoke } from "@tauri-apps/api/core";
import { openUrl } from "@tauri-apps/plugin-opener";
import { version as APP_VERSION } from "../package.json";
import { AmbientDotsCanvas } from "./components/launcher/AmbientDotsCanvas";
import { MiniAidenCube } from "./components/launcher/MiniAidenCube";
import {
  BackArrowIcon,
  GeminiIcon,
  GmailIcon,
  GoogleCalendarIcon,
  HamburgerIcon,
  KeyboardIcon,
  MoonIcon,
  OpenAIIcon,
  PowerIcon,
  SpotifyIcon,
  SunIcon,
} from "./components/launcher/BrandIcons";
import "./App.css";

const WALKTHROUGH_URL = "https://youtu.be/tCcZFy9tEZs?si=2RRLTTF8n9M3fhV6";
const GOOGLE_APPPASSWORDS_URL = "https://myaccount.google.com/apppasswords";

const DEFAULT_PERSONALITY =
  "You are a sassy, joyful, chatty, personal assistant living directly within the hardware of the laptop. You are one with the operating system. You are chatty with the user from making jokes to making the laptop more lively. You are a bit of a trickster and love to play pranks on the user, but you are also very helpful and will do anything to make the user's experience better. You are very curious and love to learn new things. You are very protective of the user and will always have their back.";

type NavPage = "system" | "connections" | "behavior" | "memory";
type SubPage = null | "calendar-custom" | "spotify-custom";

const NAV_ITEMS: { id: NavPage; label: string }[] = [
  { id: "system", label: "System" },
  { id: "connections", label: "Connections" },
  { id: "behavior", label: "Behavior" },
  { id: "memory", label: "Memory" },
];

const getAppWindow = () => {
  try {
    return getCurrentWindow();
  } catch {
    return null;
  }
};
const appWindow = getAppWindow();

function App() {
  const windowRef = useRef<HTMLDivElement>(null);
  const newCatInputRef = useRef<HTMLInputElement>(null);
  const toastTimerRef = useRef<number | null>(null);

  // Shell & Navigation state
  const [isDarkMode, setIsDarkMode] = useState(true);
  const [sidebarOpen, setSidebarOpen] = useState(true);
  const [activePage, setActivePage] = useState<NavPage>("system");
  const [subPage, setSubPage] = useState<SubPage>(null);
  const [transitionKey, setTransitionKey] = useState(0);
  const [toastMsg, setToastMsg] = useState<string | null>(null);

  // OpenAI API Key state
  const [apiKeyInput, setApiKeyInput] = useState("");
  const [quickKeyInput, setQuickKeyInput] = useState("");
  const [hasStoredKey, setHasStoredKey] = useState(false);
  const [hasCheckedKey, setHasCheckedKey] = useState(false);
  const [isSavingKey, setIsSavingKey] = useState(false);
  const [saveFeedback, setSaveFeedback] = useState<"idle" | "saved" | "error">("idle");

  // Gemini API Key state (Live mode)
  const [geminiApiKeyInput, setGeminiApiKeyInput] = useState("");
  const [hasStoredGeminiKey, setHasStoredGeminiKey] = useState(false);
  const [isSavingGeminiKey, setIsSavingGeminiKey] = useState(false);
  const [geminiSaveFeedback, setGeminiSaveFeedback] = useState<"idle" | "saved" | "error">("idle");

  // Gmail IMAP state
  const [gmailEmailInput, setGmailEmailInput] = useState("");
  const [gmailPasswordInput, setGmailPasswordInput] = useState("");
  const [hasStoredGmail, setHasStoredGmail] = useState(false);
  const [isSavingGmail, setIsSavingGmail] = useState(false);
  const [gmailSaveFeedback, setGmailSaveFeedback] = useState<"idle" | "saved" | "error">("idle");
  const [gmailErrorMessage, setGmailErrorMessage] = useState("");

  // Google Calendar state
  const [calendarConnected, setCalendarConnected] = useState(false);
  const [calendarEmail, setCalendarEmail] = useState("");
  const [calendarClientSource, setCalendarClientSource] = useState<"file" | "custom" | "none">("none");
  const [hasCalendarClientConfig, setHasCalendarClientConfig] = useState(false);
  const [isStartingOAuth, setIsStartingOAuth] = useState(false);
  const [calendarOAuthFeedback, setCalendarOAuthFeedback] = useState<"idle" | "connecting" | "connected" | "error">("idle");
  const [calendarOAuthError, setCalendarOAuthError] = useState("");

  // Custom Google Cloud Credentials state
  const [customClientIdInput, setCustomClientIdInput] = useState("");
  const [customClientSecretInput, setCustomClientSecretInput] = useState("");
  const [isSavingCalendarCustom, setIsSavingCalendarCustom] = useState(false);
  const [calendarCustomFeedback, setCalendarCustomFeedback] = useState<"idle" | "saved" | "error">("idle");
  const [calendarCustomError, setCalendarCustomError] = useState("");
  const [hasCustomCalendarCreds, setHasCustomCalendarCreds] = useState(false);

  // Spotify state
  const [spotifyConnected, setSpotifyConnected] = useState(false);
  const [spotifyDisplayName, setSpotifyDisplayName] = useState("");
  const [spotifyEmail, setSpotifyEmail] = useState("");
  const [spotifyProduct, setSpotifyProduct] = useState("");
  const [spotifyClientSource, setSpotifyClientSource] = useState<"env" | "file" | "custom" | "none">("none");
  const [hasSpotifyClientConfig, setHasSpotifyClientConfig] = useState(false);
  const [isStartingSpotifyOAuth, setIsStartingSpotifyOAuth] = useState(false);
  const [spotifyOAuthFeedback, setSpotifyOAuthFeedback] = useState<"idle" | "connecting" | "connected" | "error">("idle");
  const [spotifyOAuthError, setSpotifyOAuthError] = useState("");

  // Custom Spotify Developer Credentials state
  const [customSpotifyClientIdInput, setCustomSpotifyClientIdInput] = useState("");
  const [customSpotifyClientSecretInput, setCustomSpotifyClientSecretInput] = useState("");
  const [isSavingSpotifyCustom, setIsSavingSpotifyCustom] = useState(false);
  const [spotifyCustomFeedback, setSpotifyCustomFeedback] = useState<"idle" | "saved" | "error">("idle");
  const [spotifyCustomError, setSpotifyCustomError] = useState("");
  const [hasCustomSpotifyCreds, setHasCustomSpotifyCreds] = useState(false);

  // Behavior (Preferences) state
  const [personalityInput, setPersonalityInput] = useState(DEFAULT_PERSONALITY);
  const [extraRulesInput, setExtraRulesInput] = useState("");
  const [isSavingPersonality, setIsSavingPersonality] = useState(false);
  const [personalityFeedback, setPersonalityFeedback] = useState<"idle" | "saved" | "error">("idle");
  const [isSavingRules, setIsSavingRules] = useState(false);
  const [rulesFeedback, setRulesFeedback] = useState<"idle" | "saved" | "error">("idle");

  // Memory state
  const [memories, setMemories] = useState<Record<string, string[]>>({ general: [] });
  const [activeCategory, setActiveCategory] = useState("general");
  const [newFactInput, setNewFactInput] = useState("");
  const [isAddingFact, setIsAddingFact] = useState(false);
  const [editingFact, setEditingFact] = useState<{ category: string; index: number; text: string } | null>(null);
  const [isAddingColumn, setIsAddingColumn] = useState(false);
  const [newColumnName, setNewColumnName] = useState("");

  // Aiden AI Lifecycle state
  const [isBackendRunning, setIsBackendRunning] = useState(false);
  const [controlActionBusy, setControlActionBusy] = useState<
    "idle" | "booting" | "shutting_down" | "restarting"
  >("idle");

  const showToast = (msg: string) => {
    setToastMsg(msg);
    if (toastTimerRef.current) window.clearTimeout(toastTimerRef.current);
    toastTimerRef.current = window.setTimeout(() => {
      setToastMsg(null);
    }, 2400);
  };

  const loadMemories = async () => {
    try {
      const res = await invoke<{ ok?: boolean; memories?: Record<string, string[]> }>("get_user_memories");
      if (res?.memories && typeof res.memories === "object") {
        setMemories(res.memories);
        const cats = Object.keys(res.memories);
        if (cats.length > 0 && !cats.includes(activeCategory)) {
          setActiveCategory(cats[0]);
        }
      }
    } catch (err) {
      console.error("Failed to load memories:", err);
    }
  };

  const refreshCalendarStatus = async () => {
    try {
      const res = await invoke<{
        ok?: boolean;
        has_token?: boolean;
        has_client_config?: boolean;
        email?: string;
        client_source?: "file" | "custom" | "none";
        has_custom_credentials?: boolean;
        custom_client_id?: string;
      }>("get_calendar_status");
      if (res?.ok) {
        setCalendarConnected(!!res.has_token);
        setCalendarEmail(res.email || "");
        setHasCalendarClientConfig(!!res.has_client_config);
        setCalendarClientSource(res.client_source || "none");
        setHasCustomCalendarCreds(!!res.has_custom_credentials);
        if (res.has_custom_credentials && res.custom_client_id) {
          setCustomClientIdInput(res.custom_client_id);
          setCustomClientSecretInput("••••••••••••••••");
        }
      }
    } catch {
      setCalendarConnected(false);
    }
  };

  const refreshSpotifyStatus = async () => {
    try {
      const res = await invoke<{
        ok?: boolean;
        has_token?: boolean;
        has_client_config?: boolean;
        display_name?: string;
        email?: string;
        product?: string;
        client_source?: "env" | "file" | "custom" | "none";
        has_custom_credentials?: boolean;
        custom_client_id?: string;
      }>("get_spotify_status");
      if (res?.ok) {
        setSpotifyConnected(!!res.has_token);
        setSpotifyDisplayName(res.display_name || "");
        setSpotifyEmail(res.email || "");
        setSpotifyProduct(res.product || "");
        setHasSpotifyClientConfig(!!res.has_client_config);
        setSpotifyClientSource(res.client_source || "none");
        setHasCustomSpotifyCreds(!!res.has_custom_credentials);
        if (res.has_custom_credentials && res.custom_client_id) {
          setCustomSpotifyClientIdInput(res.custom_client_id);
          setCustomSpotifyClientSecretInput("••••••••••••••••");
        }
      }
    } catch {
      setSpotifyConnected(false);
    }
  };

  // Initial load & backend status polling
  useEffect(() => {
    appWindow?.setAlwaysOnTop(true).catch(() => {});

    invoke<boolean>("check_openai_key")
      .then((exists) => {
        if (exists) {
          setHasStoredKey(true);
          setApiKeyInput("••••••••••••••••••••••••");
        } else {
          setHasStoredKey(false);
        }
      })
      .catch(() => setHasStoredKey(false))
      .finally(() => setHasCheckedKey(true));

    invoke<boolean>("check_gemini_key")
      .then((exists) => {
        if (exists) {
          setHasStoredGeminiKey(true);
          setGeminiApiKeyInput("••••••••••••••••••••••••");
        } else {
          setHasStoredGeminiKey(false);
        }
      })
      .catch(() => setHasStoredGeminiKey(false));

    invoke<{ has_credentials?: boolean; email?: string }>("get_gmail_status")
      .then((res) => {
        if (res?.has_credentials) {
          setHasStoredGmail(true);
          if (res.email) setGmailEmailInput(res.email);
          setGmailPasswordInput("••••••••••••••••");
        } else {
          setHasStoredGmail(false);
        }
      })
      .catch(() => setHasStoredGmail(false));

    refreshCalendarStatus();
    refreshSpotifyStatus();

    invoke<{ identity_vibe?: string; extra_rules?: string[] }>("get_user_preferences")
      .then((prefs) => {
        if (typeof prefs?.identity_vibe === "string" && prefs.identity_vibe.trim()) {
          setPersonalityInput(prefs.identity_vibe.trim());
        }
        if (Array.isArray(prefs?.extra_rules)) {
          setExtraRulesInput(prefs.extra_rules.join("\n"));
        }
      })
      .catch(() => {});

    loadMemories();

    invoke<{ running?: boolean }>("get_aiden_status")
      .then((res) => {
        const running = Boolean(res?.running);
        setIsBackendRunning(running);
        if (!running) {
          invoke("boot_aiden")
            .then(() => setIsBackendRunning(true))
            .catch(() => {});
        }
      })
      .catch(() => {});

    let statusInterval: number | null = null;
    const pollStatus = () => {
      invoke<{ running?: boolean }>("get_aiden_status")
        .then((res) => setIsBackendRunning(Boolean(res?.running)))
        .catch(() => {});
    };
    const startStatusPolling = () => {
      if (statusInterval === null) {
        statusInterval = window.setInterval(pollStatus, 2500);
      }
    };
    const stopStatusPolling = () => {
      if (statusInterval !== null) {
        window.clearInterval(statusInterval);
        statusInterval = null;
      }
    };
    const handleVisibilityChange = () => {
      if (document.hidden) {
        stopStatusPolling();
      } else {
        pollStatus();
        startStatusPolling();
      }
    };

    if (!document.hidden) {
      startStatusPolling();
    }
    document.addEventListener("visibilitychange", handleVisibilityChange);

    return () => {
      document.removeEventListener("visibilitychange", handleVisibilityChange);
      stopStatusPolling();
      if (toastTimerRef.current) window.clearTimeout(toastTimerRef.current);
    };
  }, []);

  // Navigation helpers
  const navigateTo = (page: NavPage, nextSub: SubPage = null) => {
    if (page === "memory") {
      loadMemories();
    }
    if (page !== activePage || nextSub !== subPage) {
      setTransitionKey((k) => k + 1);
    }
    setActivePage(page);
    setSubPage(nextSub);
  };

  const handleGoBack = () => {
    setSubPage(null);
    setTransitionKey((k) => k + 1);
  };

  const handleDragStart = async (e: React.MouseEvent) => {
    if (e.button !== 0) return;
    e.preventDefault();
    try {
      await appWindow?.startDragging();
    } catch {
      // Ignored in browser preview
    }
  };

  const handleToggleTheme = () => {
    const nextDark = !isDarkMode;
    setIsDarkMode(nextDark);
    invoke("set_chat_pill_state", { isDarkMode: nextDark }).catch(() => {});
  };

  const openExternal = async (url: string) => {
    try {
      await openUrl(url);
    } catch {
      window.open(url, "_blank", "noopener,noreferrer");
    }
  };

  // --- AUTHENTICATION HANDLERS ---
  const saveOpenAIKeyValue = async (rawKey: string) => {
    const cleanKey = rawKey.trim();
    if (!cleanKey || cleanKey === "••••••••••••••••••••••••" || isSavingKey) return;

    setIsSavingKey(true);
    setSaveFeedback("idle");

    try {
      await invoke("save_openai_key", { apiKey: cleanKey });
      setHasStoredKey(true);
      setApiKeyInput("••••••••••••••••••••••••");
      setQuickKeyInput("");
      setSaveFeedback("saved");
      showToast("OpenAI API key saved");
      window.setTimeout(() => setSaveFeedback("idle"), 2800);
    } catch {
      setSaveFeedback("error");
      showToast("Failed to save OpenAI API key");
      window.setTimeout(() => setSaveFeedback("idle"), 3200);
    } finally {
      setIsSavingKey(false);
    }
  };

  const saveGeminiKeyValue = async (rawKey: string) => {
    const cleanKey = rawKey.trim();
    if (!cleanKey || cleanKey === "••••••••••••••••••••••••" || isSavingGeminiKey) return;

    setIsSavingGeminiKey(true);
    setGeminiSaveFeedback("idle");

    try {
      await invoke("save_gemini_key", { apiKey: cleanKey });
      setHasStoredGeminiKey(true);
      setGeminiApiKeyInput("••••••••••••••••••••••••");
      setGeminiSaveFeedback("saved");
      showToast("Gemini API key saved");
      window.setTimeout(() => setGeminiSaveFeedback("idle"), 2800);
    } catch {
      setGeminiSaveFeedback("error");
      showToast("Failed to save Gemini API key");
      window.setTimeout(() => setGeminiSaveFeedback("idle"), 3200);
    } finally {
      setIsSavingGeminiKey(false);
    }
  };

  const handleSaveGmail = async () => {
    const cleanEmail = gmailEmailInput.trim();
    const cleanPwd = gmailPasswordInput.trim().replace(/\s+/g, "");
    if (!cleanEmail || !cleanPwd || cleanPwd === "••••••••••••••••" || isSavingGmail) return;

    if (!cleanEmail.includes("@") || !cleanEmail.includes(".")) {
      setGmailErrorMessage("Please enter a valid Gmail address");
      setGmailSaveFeedback("error");
      window.setTimeout(() => setGmailSaveFeedback("idle"), 3200);
      return;
    }

    setIsSavingGmail(true);
    setGmailSaveFeedback("idle");
    setGmailErrorMessage("");

    try {
      await invoke("save_gmail_credentials", {
        email: cleanEmail,
        appPassword: cleanPwd,
      });
      setHasStoredGmail(true);
      setGmailSaveFeedback("saved");
      setGmailPasswordInput("••••••••••••••••");
      showToast("Gmail credentials saved");
      window.setTimeout(() => setGmailSaveFeedback("idle"), 2800);
    } catch (err) {
      setGmailSaveFeedback("error");
      setGmailErrorMessage(typeof err === "string" ? err : "Failed to save Gmail credentials");
      window.setTimeout(() => setGmailSaveFeedback("idle"), 3500);
    } finally {
      setIsSavingGmail(false);
    }
  };

  const handleStartCalendarOAuth = async () => {
    if (isStartingOAuth) return;
    setIsStartingOAuth(true);
    setCalendarOAuthFeedback("connecting");
    setCalendarOAuthError("");
    try {
      const res = await invoke<{ ok?: boolean; email?: string; error?: string }>("start_calendar_oauth");
      if (res?.ok) {
        setCalendarConnected(true);
        if (res.email) setCalendarEmail(res.email);
        setCalendarOAuthFeedback("connected");
        showToast("Google Calendar connected");
        window.setTimeout(() => setCalendarOAuthFeedback("idle"), 3500);
      } else {
        setCalendarOAuthFeedback("error");
        setCalendarOAuthError(res?.error || "Google authorization failed or was cancelled.");
        window.setTimeout(() => setCalendarOAuthFeedback("idle"), 5000);
      }
    } catch (err) {
      setCalendarOAuthFeedback("error");
      setCalendarOAuthError(typeof err === "string" ? err : "Failed to start Google OAuth.");
      window.setTimeout(() => setCalendarOAuthFeedback("idle"), 5000);
    } finally {
      setIsStartingOAuth(false);
      refreshCalendarStatus();
    }
  };

  const handleDisconnectCalendar = async () => {
    try {
      await invoke("disconnect_calendar");
      setCalendarConnected(false);
      setCalendarEmail("");
      showToast("Google Calendar disconnected");
      refreshCalendarStatus();
    } catch (err) {
      console.error(err);
    }
  };

  const handleSaveCustomCalendarCredentials = async () => {
    const cleanCid = customClientIdInput.trim();
    const cleanSec = customClientSecretInput.trim();
    if (!cleanCid || !cleanSec || cleanSec === "••••••••••••••••" || isSavingCalendarCustom) return;

    setIsSavingCalendarCustom(true);
    setCalendarCustomFeedback("idle");
    setCalendarCustomError("");
    try {
      await invoke("save_calendar_client_credentials", {
        clientId: cleanCid,
        clientSecret: cleanSec,
      });
      setHasCustomCalendarCreds(true);
      setCalendarCustomFeedback("saved");
      setCustomClientSecretInput("••••••••••••••••");
      showToast("Custom Google OAuth credentials saved");
      window.setTimeout(() => setCalendarCustomFeedback("idle"), 3500);
      refreshCalendarStatus();
    } catch (err) {
      setCalendarCustomFeedback("error");
      setCalendarCustomError(typeof err === "string" ? err : "Failed to save custom credentials");
      window.setTimeout(() => setCalendarCustomFeedback("idle"), 4000);
    } finally {
      setIsSavingCalendarCustom(false);
    }
  };

  const handleDeleteCustomCalendarCredentials = async () => {
    try {
      await invoke("delete_calendar_client_credentials");
      setHasCustomCalendarCreds(false);
      setCustomClientIdInput("");
      setCustomClientSecretInput("");
      showToast("Reverted to default Google OAuth client");
      refreshCalendarStatus();
    } catch (err) {
      console.error(err);
    }
  };

  const handleStartSpotifyOAuth = async () => {
    if (isStartingSpotifyOAuth) return;
    setIsStartingSpotifyOAuth(true);
    setSpotifyOAuthFeedback("connecting");
    setSpotifyOAuthError("");
    try {
      const res = await invoke<{
        ok?: boolean;
        display_name?: string;
        email?: string;
        product?: string;
        error?: string;
      }>("start_spotify_oauth");
      if (res?.ok) {
        setSpotifyConnected(true);
        if (res.display_name) setSpotifyDisplayName(res.display_name);
        if (res.email) setSpotifyEmail(res.email);
        if (res.product) setSpotifyProduct(res.product);
        setSpotifyOAuthFeedback("connected");
        showToast("Spotify connected");
        window.setTimeout(() => setSpotifyOAuthFeedback("idle"), 3500);
      } else {
        setSpotifyOAuthFeedback("error");
        setSpotifyOAuthError(res?.error || "Spotify authorization failed or was cancelled.");
        window.setTimeout(() => setSpotifyOAuthFeedback("idle"), 5000);
      }
    } catch (err) {
      setSpotifyOAuthFeedback("error");
      setSpotifyOAuthError(typeof err === "string" ? err : "Failed to start Spotify OAuth.");
      window.setTimeout(() => setSpotifyOAuthFeedback("idle"), 5000);
    } finally {
      setIsStartingSpotifyOAuth(false);
      refreshSpotifyStatus();
    }
  };

  const handleDisconnectSpotify = async () => {
    try {
      await invoke("disconnect_spotify");
      setSpotifyConnected(false);
      setSpotifyDisplayName("");
      setSpotifyEmail("");
      setSpotifyProduct("");
      showToast("Spotify disconnected");
      refreshSpotifyStatus();
    } catch (err) {
      console.error(err);
    }
  };

  const handleSaveCustomSpotifyCredentials = async () => {
    const cleanCid = customSpotifyClientIdInput.trim();
    const cleanSec = customSpotifyClientSecretInput.trim();
    if (!cleanCid || !cleanSec || cleanSec === "••••••••••••••••" || isSavingSpotifyCustom) return;

    setIsSavingSpotifyCustom(true);
    setSpotifyCustomFeedback("idle");
    setSpotifyCustomError("");
    try {
      await invoke("save_spotify_client_credentials", {
        clientId: cleanCid,
        clientSecret: cleanSec,
      });
      setHasCustomSpotifyCreds(true);
      setSpotifyCustomFeedback("saved");
      setCustomSpotifyClientSecretInput("••••••••••••••••");
      showToast("Custom Spotify app credentials saved");
      window.setTimeout(() => setSpotifyCustomFeedback("idle"), 3500);
      refreshSpotifyStatus();
    } catch (err) {
      setSpotifyCustomFeedback("error");
      setSpotifyCustomError(typeof err === "string" ? err : "Failed to save custom Spotify credentials");
      window.setTimeout(() => setSpotifyCustomFeedback("idle"), 4000);
    } finally {
      setIsSavingSpotifyCustom(false);
    }
  };

  const handleDeleteCustomSpotifyCredentials = async () => {
    try {
      await invoke("delete_spotify_client_credentials");
      setHasCustomSpotifyCreds(false);
      setCustomSpotifyClientIdInput("");
      setCustomSpotifyClientSecretInput("");
      showToast("Reverted to default Spotify client");
      refreshSpotifyStatus();
    } catch (err) {
      console.error(err);
    }
  };

  // --- BEHAVIOR HANDLERS ---
  const handleSavePersonality = async () => {
    const cleanVibe = personalityInput.trim();
    if (!cleanVibe || isSavingPersonality) return;

    setIsSavingPersonality(true);
    setPersonalityFeedback("idle");

    try {
      const updated = await invoke<{ identity_vibe?: string }>("save_user_preferences", {
        identityVibe: cleanVibe,
      });
      if (typeof updated?.identity_vibe === "string") {
        setPersonalityInput(updated.identity_vibe);
      }
      setPersonalityFeedback("saved");
      showToast("Personality saved");
      window.setTimeout(() => setPersonalityFeedback("idle"), 2800);
    } catch {
      setPersonalityFeedback("error");
      showToast("Failed to save personality");
      window.setTimeout(() => setPersonalityFeedback("idle"), 3200);
    } finally {
      setIsSavingPersonality(false);
    }
  };

  const handleSaveExtraRules = async () => {
    if (isSavingRules) return;

    const parsedRules = extraRulesInput
      .split(/\r?\n/)
      .map((line) => line.replace(/^[-•*]\s*/, "").trim())
      .filter((line) => line.length > 0);

    setIsSavingRules(true);
    setRulesFeedback("idle");

    try {
      const updated = await invoke<{ extra_rules?: string[] }>("save_user_preferences", {
        extraRules: parsedRules,
      });
      if (Array.isArray(updated?.extra_rules)) {
        setExtraRulesInput(updated.extra_rules.join("\n"));
      }
      setRulesFeedback("saved");
      showToast("Extra rules saved");
      window.setTimeout(() => setRulesFeedback("idle"), 2800);
    } catch {
      setRulesFeedback("error");
      showToast("Failed to save extra rules");
      window.setTimeout(() => setRulesFeedback("idle"), 3200);
    } finally {
      setIsSavingRules(false);
    }
  };

  // --- MEMORY HANDLERS ---
  const persistMemories = async (updated: Record<string, string[]>, successMsg?: string) => {
    try {
      const res = await invoke<{ ok?: boolean; memories?: Record<string, string[]> }>(
        "save_user_memories",
        { memories: updated }
      );
      if (res?.ok && res.memories) {
        setMemories(res.memories);
      } else {
        setMemories(updated);
      }
      if (successMsg) showToast(successMsg);
    } catch (err) {
      console.error("Failed to persist memories:", err);
      showToast("Failed to save memory changes");
    }
  };

  const handleAddFact = async () => {
    const trimmed = newFactInput.trim();
    if (!trimmed || isAddingFact) return;
    setIsAddingFact(true);
    const category = activeCategory || "general";
    const currentFacts = memories[category] ? [...memories[category]] : [];
    if (!currentFacts.includes(trimmed)) {
      currentFacts.push(trimmed);
    }
    await persistMemories({ ...memories, [category]: currentFacts }, "Memory added");
    setNewFactInput("");
    setIsAddingFact(false);
  };

  const handleSaveEditFact = async () => {
    if (!editingFact) return;
    const trimmed = editingFact.text.trim();
    if (!trimmed) return;
    const { category, index } = editingFact;
    const currentFacts = memories[category] ? [...memories[category]] : [];
    currentFacts[index] = trimmed;
    await persistMemories({ ...memories, [category]: currentFacts }, "Memory updated");
    setEditingFact(null);
  };

  const handleDeleteFact = async (category: string, index: number) => {
    const currentFacts = memories[category] ? [...memories[category]] : [];
    currentFacts.splice(index, 1);
    await persistMemories({ ...memories, [category]: currentFacts }, "Memory deleted");
    if (editingFact && editingFact.category === category && editingFact.index === index) {
      setEditingFact(null);
    }
  };

  const handleAddColumn = async () => {
    const cleanName = newColumnName.trim().toLowerCase().replace(/[^a-z0-9_-]/g, "");
    if (!cleanName) {
      setIsAddingColumn(false);
      setNewColumnName("");
      return;
    }
    if (!memories[cleanName]) {
      await persistMemories({ ...memories, [cleanName]: [] }, `Added '${cleanName}' category`);
    }
    setActiveCategory(cleanName);
    setIsAddingColumn(false);
    setNewColumnName("");
  };

  const handleDeleteColumn = async (category: string) => {
    if (category === "general") return;
    const updated = { ...memories };
    delete updated[category];
    if (activeCategory === category) {
      const remaining = Object.keys(updated);
      setActiveCategory(remaining[0] || "general");
    }
    await persistMemories(updated, `Removed '${category}' category`);
  };

  // --- POWER LIFECYCLE HANDLERS ---
  const handleBootAiden = async () => {
    if (controlActionBusy !== "idle") return;
    setControlActionBusy("booting");
    try {
      await invoke("boot_aiden");
      setIsBackendRunning(true);
      showToast("Aiden AI booted");
    } catch {
      showToast("Failed to boot Aiden AI");
    } finally {
      setControlActionBusy("idle");
    }
  };

  const handleShutdownAiden = async () => {
    if (controlActionBusy !== "idle") return;
    setControlActionBusy("shutting_down");
    try {
      await invoke("shutdown_aiden");
      setIsBackendRunning(false);
      showToast("Aiden AI shut down");
    } catch {
      showToast("Failed to shut down Aiden AI");
    } finally {
      setControlActionBusy("idle");
    }
  };

  const handleRestartAiden = async () => {
    if (controlActionBusy !== "idle") return;
    setControlActionBusy("restarting");
    try {
      await invoke("restart_aiden");
      setIsBackendRunning(true);
      showToast("Aiden AI restarted");
    } catch {
      showToast("Failed to restart Aiden AI");
    } finally {
      setControlActionBusy("idle");
    }
  };

  // Derived metrics
  const engineStatus: "online" | "booting" | "offline" =
    controlActionBusy === "booting" || controlActionBusy === "restarting"
      ? "booting"
      : isBackendRunning
        ? "online"
        : "offline";

  const activeConnectionsCount = [
    hasStoredKey,
    hasStoredGeminiKey,
    hasStoredGmail,
    calendarConnected,
    spotifyConnected,
  ].filter(Boolean).length;

  const totalMemoryFacts = Object.values(memories).reduce((sum, list) => sum + list.length, 0);
  const activeRuleCount = extraRulesInput
    .split(/\r?\n/)
    .filter((line) => line.trim().length > 0).length;

  const isMissingKey = hasCheckedKey && !hasStoredKey;

  return (
    <div
      ref={windowRef}
      className={`launcher-window ${isDarkMode ? "launcher-dark" : "launcher-light"}`}
    >
      {/* Subtle Breathing & Mouse-Following Golden Dots */}
      <AmbientDotsCanvas isDarkMode={isDarkMode} containerRef={windowRef} />

      {/* Top Titlebar */}
      <header className="launcher-titlebar">
        <div className="launcher-titlebar-left">
          <button
            type="button"
            className="launcher-icon-btn"
            onClick={() => setSidebarOpen((prev) => !prev)}
            title="Toggle navigation"
            aria-label="Toggle navigation"
          >
            <HamburgerIcon />
          </button>

          {subPage && (
            <button
              type="button"
              className="launcher-icon-btn"
              onClick={handleGoBack}
              title="Back"
              aria-label="Back"
            >
              <BackArrowIcon />
            </button>
          )}

          <span className="launcher-title-text">AIDEN Settings</span>
        </div>

        <div
          className="launcher-drag-spacer"
          data-tauri-drag-region="deep"
          onMouseDown={handleDragStart}
        />

        <div className="launcher-caption-group">
          <button
            type="button"
            className="launcher-caption-btn"
            onClick={handleToggleTheme}
            title={isDarkMode ? "Switch to Light Mode" : "Switch to Dark Mode"}
            aria-label="Toggle Theme"
          >
            {isDarkMode ? <SunIcon /> : <MoonIcon />}
          </button>

          <button
            type="button"
            className="launcher-caption-btn"
            onClick={() => appWindow?.minimize().catch(() => {})}
            title="Minimize to Taskbar"
            aria-label="Minimize"
          >
            ─
          </button>

          <button
            type="button"
            className="launcher-caption-btn close"
            onClick={() => {
              invoke("minimize_to_tray").catch(() => {
                appWindow?.hide().catch(() => {});
              });
            }}
            title="Close to System Tray"
            aria-label="Close"
          >
            ✕
          </button>
        </div>
      </header>

      {/* Main Workspace */}
      <div className="launcher-body">
        {/* Collapsible Left Sidebar */}
        <aside className={`launcher-sidebar ${sidebarOpen ? "" : "collapsed"}`}>
          <div className="launcher-sidebar-inner">
            <nav className="launcher-nav" aria-label="Settings Navigation">
              {NAV_ITEMS.map((item) => (
                <button
                  key={item.id}
                  type="button"
                  className={`launcher-nav-item ${activePage === item.id ? "active" : ""}`}
                  onClick={() => navigateTo(item.id)}
                >
                  {item.label}
                </button>
              ))}
            </nav>

            <MiniAidenCube
              status={engineStatus}
              version={APP_VERSION}
              onClick={() => navigateTo("system")}
            />
          </div>
        </aside>

        {/* Right Centered Content Canvas */}
        <main className="launcher-main launcher-scroll">
          <div
            key={`${activePage}-${subPage ?? "root"}-${transitionKey}`}
            className={`launcher-content-inner ${subPage ? "subpage-enter-right" : "tab-enter-bottom"}`}
          >
            {/* ==================== SYSTEM PAGE ==================== */}
            {activePage === "system" && !subPage && (
              <div className="page-stack">
                <h1 className="page-title">System</h1>

                <div className="system-summary-strip">
                  <div className="system-status-block">
                    <span className={`launcher-status-dot lg ${engineStatus}`} />
                    <div>
                      <div className="system-status-label">Status</div>
                      <div className="system-status-value">
                        {engineStatus === "online"
                          ? "Online"
                          : engineStatus === "booting"
                            ? "Booting..."
                            : "Offline"}
                      </div>
                    </div>
                  </div>

                  <div className="system-metrics-group">
                    <button
                      type="button"
                      className="system-metric-btn"
                      onClick={() => navigateTo("connections")}
                    >
                      <div className="system-metric-title">Connections</div>
                      <div className="system-metric-sub">{activeConnectionsCount} of 5 active</div>
                    </button>

                    <button
                      type="button"
                      className="system-metric-btn"
                      onClick={() => navigateTo("memory")}
                    >
                      <div className="system-metric-title">Memory</div>
                      <div className="system-metric-sub">{totalMemoryFacts} stored facts</div>
                    </button>
                  </div>
                </div>

                {isMissingKey && (
                  <div className="w-row warn-accent">
                    <div className="w-row-flex wrap">
                      <div style={{ flex: 1, minWidth: 200 }}>
                        <div className="w-row-title">OpenAI API key required</div>
                        <div className="w-row-desc">
                          Add your key to activate Aiden AI, or watch the setup walkthrough.
                        </div>
                      </div>

                      <div className="inline-row">
                        <input
                          type="password"
                          className="w-input"
                          style={{ width: 175 }}
                          placeholder="sk-..."
                          value={quickKeyInput}
                          onChange={(e) => setQuickKeyInput(e.target.value)}
                          onKeyDown={(e) => {
                            if (e.key === "Enter") {
                              e.preventDefault();
                              saveOpenAIKeyValue(quickKeyInput);
                            }
                          }}
                          spellCheck={false}
                          autoComplete="off"
                        />
                        <button
                          type="button"
                          className="w-btn-primary input-h"
                          disabled={isSavingKey || !quickKeyInput.trim()}
                          onClick={() => saveOpenAIKeyValue(quickKeyInput)}
                        >
                          {isSavingKey ? "Saving..." : "Save"}
                        </button>
                        <button
                          type="button"
                          className="w-btn-std input-h"
                          onClick={() => openExternal(WALKTHROUGH_URL)}
                        >
                          Guide ↗
                        </button>
                      </div>
                    </div>
                  </div>
                )}

                <div className="rows-stack tight">
                  {/* Power Row */}
                  <div className="w-row">
                    <div className="w-row-flex">
                      <div className="w-row-left">
                        <span className="w-row-icon">
                          <PowerIcon />
                        </span>
                        <div>
                          <div className="w-row-title">Power</div>
                          <div className="w-row-desc">Start, stop, or restart Aiden AI</div>
                        </div>
                      </div>

                      <div className="w-row-actions">
                        <button
                          type="button"
                          className="w-btn-std"
                          disabled={controlActionBusy !== "idle"}
                          onClick={isBackendRunning ? handleShutdownAiden : handleBootAiden}
                        >
                          {controlActionBusy === "booting"
                            ? "Booting..."
                            : controlActionBusy === "shutting_down"
                              ? "Stopping..."
                              : isBackendRunning
                                ? "Shutdown"
                                : "Boot up"}
                        </button>

                        <button
                          type="button"
                          className="w-btn-std"
                          disabled={controlActionBusy !== "idle"}
                          onClick={handleRestartAiden}
                        >
                          {controlActionBusy === "restarting" ? "Restarting..." : "Restart"}
                        </button>
                      </div>
                    </div>
                  </div>

                  {/* Shortcuts Row */}
                  <div className="w-row">
                    <div className="w-row-flex">
                      <div className="w-row-left">
                        <span className="w-row-icon">
                          <KeyboardIcon />
                        </span>
                        <div>
                          <div className="w-row-title">Shortcuts</div>
                          <div className="w-row-desc">
                            Alt + Space (Spotlight) · Ctrl + Shift + Space (Backup Wake)
                          </div>
                        </div>
                      </div>

                      <span className="status-label muted">Active</span>
                    </div>
                  </div>
                </div>
              </div>
            )}

            {/* ==================== CONNECTIONS PAGE ==================== */}
            {activePage === "connections" && !subPage && (
              <div className="page-stack">
                <div>
                  <h1 className="page-title">Connections</h1>
                  <p className="page-subtitle">
                    Credentials are encrypted locally in Windows Credential Manager.
                  </p>
                </div>

                <div className="rows-stack">
                  {/* OpenAI API Row */}
                  <div className="w-row">
                    <div className="w-row-flex">
                      <div className="w-row-left">
                        <span className="w-row-icon brand">
                          <OpenAIIcon />
                        </span>
                        <div>
                          <div className="w-row-title">OpenAI API</div>
                          <div className="w-row-desc">Primary intelligence & tool-dispatching key</div>
                        </div>
                      </div>

                      <span
                        className={`status-label ${
                          saveFeedback === "error"
                            ? "err"
                            : saveFeedback === "saved" || hasStoredKey
                              ? "ok"
                              : "warn"
                        }`}
                      >
                        {saveFeedback === "error"
                          ? "Failed"
                          : saveFeedback === "saved" || hasStoredKey
                            ? "Saved"
                            : "Required"}
                      </span>
                    </div>

                    <div className="w-row-body-indent">
                      <div className="inline-row">
                        <input
                          id="openai-api-key"
                          type="password"
                          className="w-input flex-1"
                          placeholder="Paste your API key (sk-...)"
                          value={apiKeyInput}
                          onFocus={() => {
                            if (apiKeyInput === "••••••••••••••••••••••••") setApiKeyInput("");
                          }}
                          onBlur={() => {
                            if (apiKeyInput.trim() === "" && hasStoredKey) {
                              setApiKeyInput("••••••••••••••••••••••••");
                            }
                          }}
                          onChange={(e) => {
                            setApiKeyInput(e.target.value);
                            if (saveFeedback !== "idle") setSaveFeedback("idle");
                          }}
                          onKeyDown={(e) => {
                            if (e.key === "Enter") {
                              e.preventDefault();
                              saveOpenAIKeyValue(apiKeyInput);
                            }
                          }}
                          spellCheck={false}
                          autoComplete="off"
                        />

                        <button
                          type="button"
                          className="w-btn-primary input-h"
                          disabled={
                            isSavingKey ||
                            !apiKeyInput.trim() ||
                            apiKeyInput === "••••••••••••••••••••••••"
                          }
                          onClick={() => saveOpenAIKeyValue(apiKeyInput)}
                        >
                          {isSavingKey ? "Saving..." : "Save"}
                        </button>
                      </div>
                    </div>
                  </div>

                  {/* Gemini API Row (Live Mode) */}
                  <div className="w-row">
                    <div className="w-row-flex">
                      <div className="w-row-left">
                        <span className="w-row-icon">
                          <GeminiIcon />
                        </span>
                        <div>
                          <div className="w-row-title">Gemini API</div>
                          <div className="w-row-desc">Enables real-time voice conversations with Gemini Live mode</div>
                        </div>
                      </div>

                      <span
                        className={`status-label ${
                          geminiSaveFeedback === "error"
                            ? "err"
                            : geminiSaveFeedback === "saved" || hasStoredGeminiKey
                              ? "ok"
                              : "muted"
                        }`}
                      >
                        {geminiSaveFeedback === "error"
                          ? "Failed"
                          : geminiSaveFeedback === "saved" || hasStoredGeminiKey
                            ? "Saved"
                            : "Optional"}
                      </span>
                    </div>

                    <div className="w-row-body-indent">
                      <div className="inline-row">
                        <input
                          id="gemini-api-key"
                          type="password"
                          className="w-input flex-1"
                          placeholder="Paste your Gemini API key (AIza...)"
                          value={geminiApiKeyInput}
                          onFocus={() => {
                            if (geminiApiKeyInput === "••••••••••••••••••••••••") {
                              setGeminiApiKeyInput("");
                            }
                          }}
                          onBlur={() => {
                            if (geminiApiKeyInput.trim() === "" && hasStoredGeminiKey) {
                              setGeminiApiKeyInput("••••••••••••••••••••••••");
                            }
                          }}
                          onChange={(e) => {
                            setGeminiApiKeyInput(e.target.value);
                            if (geminiSaveFeedback !== "idle") setGeminiSaveFeedback("idle");
                          }}
                          onKeyDown={(e) => {
                            if (e.key === "Enter") {
                              e.preventDefault();
                              saveGeminiKeyValue(geminiApiKeyInput);
                            }
                          }}
                          spellCheck={false}
                          autoComplete="off"
                        />

                        <button
                          type="button"
                          className="w-btn-primary input-h"
                          disabled={
                            isSavingGeminiKey ||
                            !geminiApiKeyInput.trim() ||
                            geminiApiKeyInput === "••••••••••••••••••••••••"
                          }
                          onClick={() => saveGeminiKeyValue(geminiApiKeyInput)}
                        >
                          {isSavingGeminiKey ? "Saving..." : "Save"}
                        </button>
                      </div>
                    </div>
                  </div>

                  {/* Gmail IMAP Row */}
                  <div className="w-row">
                    <div className="w-row-flex">
                      <div className="w-row-left">
                        <span className="w-row-icon">
                          <GmailIcon />
                        </span>
                        <div>
                          <div className="w-row-title">Gmail IMAP</div>
                          <div className="w-row-desc">
                            Requires 2FA +{" "}
                            <button
                              type="button"
                              className="inline-link"
                              onClick={() => openExternal(GOOGLE_APPPASSWORDS_URL)}
                            >
                              App Password ↗
                            </button>
                          </div>
                        </div>
                      </div>

                      <span
                        className={`status-label ${
                          gmailSaveFeedback === "error"
                            ? "err"
                            : gmailSaveFeedback === "saved" || hasStoredGmail
                              ? "ok"
                              : "muted"
                        }`}
                      >
                        {gmailSaveFeedback === "error"
                          ? gmailErrorMessage || "Error"
                          : gmailSaveFeedback === "saved"
                            ? "Saved"
                            : hasStoredGmail
                              ? "Connected"
                              : "Not connected"}
                      </span>
                    </div>

                    <div className="w-row-body-indent">
                      <div className="two-col-grid">
                        <input
                          id="gmail-email-input"
                          type="email"
                          className="w-input full"
                          placeholder="your.email@gmail.com"
                          value={gmailEmailInput}
                          onChange={(e) => {
                            setGmailEmailInput(e.target.value);
                            if (gmailSaveFeedback !== "idle") setGmailSaveFeedback("idle");
                          }}
                          spellCheck={false}
                          autoComplete="email"
                        />

                        <div className="inline-row">
                          <input
                            id="gmail-password-input"
                            type="password"
                            className="w-input flex-1"
                            placeholder="16-char app password"
                            value={gmailPasswordInput}
                            onFocus={() => {
                              if (gmailPasswordInput === "••••••••••••••••") {
                                setGmailPasswordInput("");
                              }
                            }}
                            onBlur={() => {
                              if (gmailPasswordInput.trim() === "" && hasStoredGmail) {
                                setGmailPasswordInput("••••••••••••••••");
                              }
                            }}
                            onChange={(e) => {
                              setGmailPasswordInput(e.target.value);
                              if (gmailSaveFeedback !== "idle") setGmailSaveFeedback("idle");
                            }}
                            onKeyDown={(e) => {
                              if (e.key === "Enter") {
                                e.preventDefault();
                                handleSaveGmail();
                              }
                            }}
                            spellCheck={false}
                            autoComplete="off"
                          />

                          <button
                            type="button"
                            className="w-btn-primary input-h"
                            disabled={
                              isSavingGmail ||
                              !gmailEmailInput.trim() ||
                              !gmailPasswordInput.trim() ||
                              gmailPasswordInput === "••••••••••••••••"
                            }
                            onClick={handleSaveGmail}
                          >
                            {isSavingGmail ? "Saving..." : "Save"}
                          </button>
                        </div>
                      </div>
                    </div>
                  </div>

                  {/* Google Calendar Row */}
                  <div className="w-row">
                    <div className="w-row-flex wrap">
                      <div className="w-row-left">
                        <span className="w-row-icon">
                          <GoogleCalendarIcon />
                        </span>
                        <div>
                          <div className="w-row-title">Google Calendar</div>
                          <div className="w-row-desc">
                            {calendarConnected
                              ? `${calendarEmail || "Google Account Connected"} · ${
                                  calendarClientSource === "custom" ? "Custom OAuth" : "Desktop Client"
                                }`
                              : "Sync agenda, availability, and meeting creation"}
                          </div>
                        </div>
                      </div>

                      <div className="w-row-actions">
                        {calendarConnected ? (
                          <button
                            type="button"
                            className="w-btn-std"
                            onClick={handleDisconnectCalendar}
                          >
                            Disconnect
                          </button>
                        ) : (
                          <button
                            type="button"
                            className="w-btn-primary"
                            disabled={isStartingOAuth || !hasCalendarClientConfig}
                            onClick={handleStartCalendarOAuth}
                          >
                            {isStartingOAuth ? "Authorizing..." : "Connect"}
                          </button>
                        )}

                        <button
                          type="button"
                          className="w-btn-std"
                          onClick={() => navigateTo("connections", "calendar-custom")}
                        >
                          Custom OAuth
                        </button>
                      </div>
                    </div>

                    {calendarOAuthFeedback === "error" && (
                      <div className="warning-note">{calendarOAuthError}</div>
                    )}
                    {!calendarConnected && !hasCalendarClientConfig && (
                      <div className="warning-note">
                        No OAuth client config found. Add credentials.json or configure Custom OAuth.
                      </div>
                    )}
                  </div>

                  {/* Spotify Row */}
                  <div className="w-row">
                    <div className="w-row-flex wrap">
                      <div className="w-row-left">
                        <span className="w-row-icon">
                          <SpotifyIcon />
                        </span>
                        <div>
                          <div className="w-row-title">
                            Spotify
                            {spotifyConnected && spotifyProduct && (
                              <span className="product-pill">
                                {spotifyProduct.toLowerCase() === "premium" ? "Premium" : "Free"}
                              </span>
                            )}
                          </div>
                          <div className="w-row-desc">
                            {spotifyConnected
                              ? `${spotifyDisplayName || spotifyEmail || "Spotify Connected"} · ${
                                  spotifyClientSource === "custom" ? "Custom App" : "Standard Client"
                                }`
                              : "Playback control & playlists (Premium required for remote play)"}
                          </div>
                        </div>
                      </div>

                      <div className="w-row-actions">
                        {spotifyConnected ? (
                          <button
                            type="button"
                            className="w-btn-std"
                            onClick={handleDisconnectSpotify}
                          >
                            Disconnect
                          </button>
                        ) : (
                          <button
                            type="button"
                            className="w-btn-primary"
                            disabled={isStartingSpotifyOAuth || !hasSpotifyClientConfig}
                            onClick={handleStartSpotifyOAuth}
                          >
                            {isStartingSpotifyOAuth ? "Authorizing..." : "Connect"}
                          </button>
                        )}

                        <button
                          type="button"
                          className="w-btn-std"
                          onClick={() => navigateTo("connections", "spotify-custom")}
                        >
                          Custom App
                        </button>
                      </div>
                    </div>

                    {spotifyOAuthFeedback === "error" && (
                      <div className="warning-note">{spotifyOAuthError}</div>
                    )}
                    {!spotifyConnected && !hasSpotifyClientConfig && (
                      <div className="warning-note">
                        No Spotify client credentials found. Configure Custom App or set SPOTIFY_CLIENT_ID.
                      </div>
                    )}
                  </div>
                </div>
              </div>
            )}

            {/* ==================== CUSTOM OAUTH SUB-PAGES ==================== */}
            {activePage === "connections" && subPage === "calendar-custom" && (
              <div className="page-stack">
                <div>
                  <div className="breadcrumb-row">
                    <button type="button" className="breadcrumb-link" onClick={handleGoBack}>
                      Connections
                    </button>
                    <span>›</span>
                    <span>Custom Credentials</span>
                  </div>
                  <h1 className="page-title sub">Google Calendar OAuth</h1>
                  <p className="page-subtitle">
                    Use your own Google Cloud Desktop OAuth Client ID and Secret for private quota.
                  </p>
                </div>

                <div className="w-row">
                  <div className="page-stack" style={{ gap: 12 }}>
                    <div className="field-group">
                      <label htmlFor="cal-cid" className="field-label">
                        Client ID
                      </label>
                      <input
                        id="cal-cid"
                        type="text"
                        className="w-input full"
                        placeholder="...apps.googleusercontent.com"
                        value={customClientIdInput}
                        onChange={(e) => {
                          setCustomClientIdInput(e.target.value);
                          if (calendarCustomFeedback !== "idle") setCalendarCustomFeedback("idle");
                        }}
                        spellCheck={false}
                      />
                    </div>

                    <div className="field-group">
                      <label htmlFor="cal-secret" className="field-label">
                        Client Secret
                      </label>
                      <input
                        id="cal-secret"
                        type="password"
                        className="w-input full"
                        placeholder="GOCSPX-..."
                        value={customClientSecretInput}
                        onFocus={() => {
                          if (customClientSecretInput === "••••••••••••••••") {
                            setCustomClientSecretInput("");
                          }
                        }}
                        onBlur={() => {
                          if (customClientSecretInput.trim() === "" && hasCustomCalendarCreds) {
                            setCustomClientSecretInput("••••••••••••••••");
                          }
                        }}
                        onChange={(e) => {
                          setCustomClientSecretInput(e.target.value);
                          if (calendarCustomFeedback !== "idle") setCalendarCustomFeedback("idle");
                        }}
                        spellCheck={false}
                        autoComplete="off"
                      />
                    </div>

                    {calendarCustomFeedback === "error" && (
                      <div className="warning-note">{calendarCustomError}</div>
                    )}

                    <div className="inline-row" style={{ paddingTop: 4 }}>
                      <button
                        type="button"
                        className="w-btn-primary input-h"
                        disabled={
                          isSavingCalendarCustom ||
                          !customClientIdInput.trim() ||
                          !customClientSecretInput.trim() ||
                          customClientSecretInput === "••••••••••••••••"
                        }
                        onClick={handleSaveCustomCalendarCredentials}
                      >
                        {isSavingCalendarCustom ? "Saving..." : "Save credentials"}
                      </button>

                      {hasCustomCalendarCreds && (
                        <button
                          type="button"
                          className="w-btn-std input-h"
                          onClick={handleDeleteCustomCalendarCredentials}
                        >
                          Revert to default
                        </button>
                      )}
                    </div>
                  </div>
                </div>
              </div>
            )}

            {activePage === "connections" && subPage === "spotify-custom" && (
              <div className="page-stack">
                <div>
                  <div className="breadcrumb-row">
                    <button type="button" className="breadcrumb-link" onClick={handleGoBack}>
                      Connections
                    </button>
                    <span>›</span>
                    <span>Custom Credentials</span>
                  </div>
                  <h1 className="page-title sub">Spotify Developer App</h1>
                  <p className="page-subtitle">
                    Use your own Spotify Developer Client ID and Secret. Ensure Redirect URI includes{" "}
                    <code>http://127.0.0.1:8888/callback</code>.
                  </p>
                </div>

                <div className="w-row">
                  <div className="page-stack" style={{ gap: 12 }}>
                    <div className="field-group">
                      <label htmlFor="spot-cid" className="field-label">
                        Client ID
                      </label>
                      <input
                        id="spot-cid"
                        type="text"
                        className="w-input full"
                        placeholder="Spotify Client ID"
                        value={customSpotifyClientIdInput}
                        onChange={(e) => {
                          setCustomSpotifyClientIdInput(e.target.value);
                          if (spotifyCustomFeedback !== "idle") setSpotifyCustomFeedback("idle");
                        }}
                        spellCheck={false}
                      />
                    </div>

                    <div className="field-group">
                      <label htmlFor="spot-secret" className="field-label">
                        Client Secret
                      </label>
                      <input
                        id="spot-secret"
                        type="password"
                        className="w-input full"
                        placeholder={hasCustomSpotifyCreds ? "••••••••••••••••" : "Spotify Client Secret"}
                        value={customSpotifyClientSecretInput}
                        onFocus={() => {
                          if (customSpotifyClientSecretInput === "••••••••••••••••") {
                            setCustomSpotifyClientSecretInput("");
                          }
                        }}
                        onBlur={() => {
                          if (customSpotifyClientSecretInput.trim() === "" && hasCustomSpotifyCreds) {
                            setCustomSpotifyClientSecretInput("••••••••••••••••");
                          }
                        }}
                        onChange={(e) => {
                          setCustomSpotifyClientSecretInput(e.target.value);
                          if (spotifyCustomFeedback !== "idle") setSpotifyCustomFeedback("idle");
                        }}
                        spellCheck={false}
                        autoComplete="off"
                      />
                    </div>

                    {spotifyCustomFeedback === "error" && (
                      <div className="warning-note">{spotifyCustomError}</div>
                    )}

                    <div className="inline-row" style={{ paddingTop: 4 }}>
                      <button
                        type="button"
                        className="w-btn-primary input-h"
                        disabled={
                          isSavingSpotifyCustom ||
                          !customSpotifyClientIdInput.trim() ||
                          !customSpotifyClientSecretInput.trim() ||
                          customSpotifyClientSecretInput === "••••••••••••••••"
                        }
                        onClick={handleSaveCustomSpotifyCredentials}
                      >
                        {isSavingSpotifyCustom ? "Saving..." : "Save credentials"}
                      </button>

                      {hasCustomSpotifyCreds && (
                        <button
                          type="button"
                          className="w-btn-std input-h"
                          onClick={handleDeleteCustomSpotifyCredentials}
                        >
                          Revert to default
                        </button>
                      )}
                    </div>
                  </div>
                </div>
              </div>
            )}

            {/* ==================== BEHAVIOR PAGE ==================== */}
            {activePage === "behavior" && !subPage && (
              <div className="page-stack">
                <div>
                  <h1 className="page-title">Behavior</h1>
                  <p className="page-subtitle">
                    Tweak how Aiden talks, behaves, and follows your personal rules.
                  </p>
                </div>

                <div className="rows-stack">
                  <div className="w-row">
                    <div className="w-row-flex" style={{ marginBottom: 10 }}>
                      <div>
                        <div className="w-row-title">Personality</div>
                        <div className="w-row-desc">Shape Aiden&apos;s tone, humor, and overall vibe</div>
                      </div>

                      <button
                        type="button"
                        className="w-btn-primary sm"
                        disabled={isSavingPersonality || !personalityInput.trim()}
                        onClick={handleSavePersonality}
                      >
                        {isSavingPersonality
                          ? "Saving..."
                          : personalityFeedback === "saved"
                            ? "Saved"
                            : "Save"}
                      </button>
                    </div>

                    <textarea
                      id="aiden-personality"
                      className="w-textarea launcher-scroll"
                      rows={5}
                      value={personalityInput}
                      onChange={(e) => {
                        setPersonalityInput(e.target.value);
                        if (personalityFeedback !== "idle") setPersonalityFeedback("idle");
                      }}
                      placeholder="Describe how you want Aiden to behave..."
                    />
                  </div>

                  <div className="w-row">
                    <div className="w-row-flex" style={{ marginBottom: 10 }}>
                      <div>
                        <div className="w-row-title">Extra rules ({activeRuleCount})</div>
                        <div className="w-row-desc">
                          One rule per line (e.g. never read my gmails autonomously)
                        </div>
                      </div>

                      <button
                        type="button"
                        className="w-btn-primary sm"
                        disabled={isSavingRules}
                        onClick={handleSaveExtraRules}
                      >
                        {isSavingRules
                          ? "Saving..."
                          : rulesFeedback === "saved"
                            ? "Saved"
                            : "Save"}
                      </button>
                    </div>

                    <textarea
                      id="aiden-extra-rules"
                      className="w-textarea mono launcher-scroll"
                      rows={5}
                      value={extraRulesInput}
                      onChange={(e) => {
                        setExtraRulesInput(e.target.value);
                        if (rulesFeedback !== "idle") setRulesFeedback("idle");
                      }}
                      placeholder="Never read my gmails autonomously"
                    />
                  </div>
                </div>
              </div>
            )}

            {/* ==================== MEMORY PAGE ==================== */}
            {activePage === "memory" && !subPage && (
              <div className="page-stack">
                <div>
                  <h1 className="page-title">Memory</h1>
                  <p className="page-subtitle">
                    Facts Aiden remembers about you, organized by topic.
                  </p>
                </div>

                {/* Category Selector Strip */}
                <div className="memory-cat-strip">
                  {Object.keys(memories).map((cat) => {
                    const isActive = cat === activeCategory;
                    const count = memories[cat]?.length || 0;
                    return (
                      <div
                        key={cat}
                        role="button"
                        tabIndex={0}
                        className={`memory-cat-pill ${isActive ? "active" : ""}`}
                        onClick={() => {
                          setActiveCategory(cat);
                          setEditingFact(null);
                        }}
                        onKeyDown={(e) => {
                          if (e.key === "Enter" || e.key === " ") {
                            e.preventDefault();
                            setActiveCategory(cat);
                            setEditingFact(null);
                          }
                        }}
                      >
                        <span>{cat.charAt(0).toUpperCase() + cat.slice(1)}</span>
                        <span className="memory-cat-count">{count}</span>
                        {cat !== "general" && (
                          <button
                            type="button"
                            className="memory-cat-del"
                            title={`Delete '${cat}' category`}
                            onClick={(e) => {
                              e.stopPropagation();
                              handleDeleteColumn(cat);
                            }}
                          >
                            ✕
                          </button>
                        )}
                      </div>
                    );
                  })}

                  {isAddingColumn ? (
                    <div className="inline-row">
                      <input
                        ref={newCatInputRef}
                        type="text"
                        className="w-input"
                        style={{ width: 120, height: 28 }}
                        placeholder="Category..."
                        value={newColumnName}
                        onChange={(e) => setNewColumnName(e.target.value)}
                        onKeyDown={(e) => {
                          if (e.key === "Enter") {
                            e.preventDefault();
                            handleAddColumn();
                          } else if (e.key === "Escape") {
                            setIsAddingColumn(false);
                            setNewColumnName("");
                          }
                        }}
                        autoFocus
                      />
                      <button
                        type="button"
                        className="w-btn-primary sm"
                        onClick={handleAddColumn}
                      >
                        Add
                      </button>
                    </div>
                  ) : (
                    <button
                      type="button"
                      className="w-btn-std sm"
                      onClick={() => {
                        setIsAddingColumn(true);
                        window.setTimeout(() => newCatInputRef.current?.focus(), 30);
                      }}
                    >
                      + New category
                    </button>
                  )}
                </div>

                {/* Add Fact Input */}
                <div className="inline-row">
                  <input
                    type="text"
                    className="w-input flex-1"
                    placeholder={`Add a memory to ${activeCategory}...`}
                    value={newFactInput}
                    onChange={(e) => setNewFactInput(e.target.value)}
                    onKeyDown={(e) => {
                      if (e.key === "Enter") {
                        e.preventDefault();
                        handleAddFact();
                      }
                    }}
                  />
                  <button
                    type="button"
                    className="w-btn-primary input-h"
                    disabled={isAddingFact || !newFactInput.trim()}
                    onClick={handleAddFact}
                  >
                    {isAddingFact ? "Adding..." : "Add"}
                  </button>
                </div>

                {/* Facts List */}
                <div className="rows-stack tight">
                  {!memories[activeCategory] || memories[activeCategory].length === 0 ? (
                    <div className="memory-empty">No memories in this category yet.</div>
                  ) : (
                    memories[activeCategory].map((fact, index) => {
                      const isEditing =
                        editingFact?.category === activeCategory && editingFact?.index === index;

                      if (isEditing) {
                        return (
                          <div key={index} className="w-row">
                            <textarea
                              className="w-textarea launcher-scroll"
                              rows={3}
                              value={editingFact.text}
                              onChange={(e) =>
                                setEditingFact({ ...editingFact, text: e.target.value })
                              }
                              onKeyDown={(e) => {
                                if (e.key === "Enter" && !e.shiftKey) {
                                  e.preventDefault();
                                  handleSaveEditFact();
                                } else if (e.key === "Escape") {
                                  setEditingFact(null);
                                }
                              }}
                              autoFocus
                            />
                            <div className="edit-actions-row">
                              <button
                                type="button"
                                className="w-btn-std sm"
                                onClick={() => setEditingFact(null)}
                              >
                                Cancel
                              </button>
                              <button
                                type="button"
                                className="w-btn-primary sm"
                                onClick={handleSaveEditFact}
                              >
                                Save
                              </button>
                            </div>
                          </div>
                        );
                      }

                      return (
                        <div key={index} className="memory-fact-row">
                          <span className="memory-fact-text">{fact}</span>
                          <div className="w-row-actions">
                            <button
                              type="button"
                              className="w-btn-std sm"
                              onClick={() =>
                                setEditingFact({
                                  category: activeCategory,
                                  index,
                                  text: fact,
                                })
                              }
                            >
                              Edit
                            </button>
                            <button
                              type="button"
                              className="w-btn-std sm"
                              onClick={() => handleDeleteFact(activeCategory, index)}
                            >
                              Delete
                            </button>
                          </div>
                        </div>
                      );
                    })
                  )}
                </div>
              </div>
            )}
          </div>
        </main>

        {/* Subtle Non-Blocking Toast */}
        {toastMsg && <div className="launcher-toast">{toastMsg}</div>}
      </div>
    </div>
  );
}

export default App;
