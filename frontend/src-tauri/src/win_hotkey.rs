//! Native Win32 low-level keyboard hook (`WH_KEYBOARD_LL`) for the `Alt + Space` global shortcut:
//!
//! - Intercepts `Alt + Space` (`VK_LMENU` or `VK_RMENU` + `VK_SPACE`) cleanly with zero conflicts
//!   on solo `Alt` taps or any other `Alt + *` system shortcuts (`Alt+Tab`, `Alt+F4`, `Alt+Shift+*`,
//!   `Ctrl+Alt+*`, `AltGr+Space`, `Win+Alt+*`, etc. all pass straight through 100% natively).
//! - On `Alt + Space` key-down, swallows `VK_SPACE`, injects a harmless `0xFF` key-up chord
//!   suppressor so releasing `Alt` never focuses the active window's menu bar, and toggles
//!   AIDEN (`Awake <-> Full Sleep`, or restores a soft-hidden Chat Pill).

pub const VK_LMENU_CODE: u32 = 0xA4;
pub const VK_RMENU_CODE: u32 = 0xA5;
pub const VK_MENU_CODE: u32 = 0x12;
pub const VK_SPACE_CODE: u32 = 0x20;
pub const VK_ESCAPE_CODE: u32 = 0x1B;
#[cfg(target_os = "windows")]
const AIDEN_INJECTED_TAG: usize = 0x4149_444E; // "AIDN"

const DEBOUNCE_MS: u64 = 160;
const STALE_HOLD_MS: u64 = 5000;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum HotkeyEvent {
    /// `Alt + Space`: Wake when asleep, Restore when in standby, Full Sleep when visible.
    Toggle,
    /// `Esc` while Chat Pill is visible (even unfocused): Soft-hide into Standby.
    Standby,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum HookAction {
    /// Pass event unchanged to Windows (`CallNextHookEx`).
    PassThrough,
    /// Swallow event completely (`return LRESULT(1)`), send nothing.
    Swallow,
    /// Swallow `VK_SPACE DOWN`, suppress menu-bar activation on `Alt` release, and toggle AIDEN.
    SwallowAndTriggerAiden,
    /// Swallow `VK_ESCAPE DOWN` while pill is visible and put AIDEN into Standby (soft-hide).
    SwallowAndStandbyAiden,
}

/// Pure, allocation-free, unit-tested `Alt + Space` & `Esc` state machine.
#[derive(Debug, Default)]
pub struct WinKeyStateMachine {
    lalt_down: bool,
    ralt_down: bool,
    space_swallowed: bool,
    esc_swallowed: bool,
    last_activity_ms: u64,
    last_trigger_ms: u64,
    has_triggered: bool,
    last_esc_trigger_ms: u64,
    has_esc_triggered: bool,
}

impl WinKeyStateMachine {
    pub const fn new() -> Self {
        Self {
            lalt_down: false,
            ralt_down: false,
            space_swallowed: false,
            esc_swallowed: false,
            last_activity_ms: 0,
            last_trigger_ms: 0,
            has_triggered: false,
            last_esc_trigger_ms: 0,
            has_esc_triggered: false,
        }
    }

    pub fn reset(&mut self) {
        self.lalt_down = false;
        self.ralt_down = false;
        self.space_swallowed = false;
        self.esc_swallowed = false;
        self.last_activity_ms = 0;
    }

    /// Processes a single low-level keyboard event.
    /// Must remain branch-minimal and allocation-free so `WH_KEYBOARD_LL` returns in microseconds.
    pub fn on_key_event(
        &mut self,
        vk_code: u32,
        is_down: bool,
        is_injected: bool,
        alt_physically_held: bool,
        other_modifier_held: bool,
        pill_visible: bool,
        now_ms: u64,
    ) -> HookAction {
        if is_injected {
            return HookAction::PassThrough;
        }

        // Stale safety recovery if a secure desktop (UAC / Winlogon) swallowed key-up events.
        if (self.lalt_down || self.ralt_down || self.space_swallowed || self.esc_swallowed)
            && now_ms.saturating_sub(self.last_activity_ms) > STALE_HOLD_MS
        {
            self.reset();
        }

        if vk_code == VK_LMENU_CODE {
            self.lalt_down = is_down;
            self.last_activity_ms = now_ms;
            if !is_down && !self.ralt_down {
                self.space_swallowed = false;
            }
            return HookAction::PassThrough;
        }

        if vk_code == VK_RMENU_CODE {
            self.ralt_down = is_down;
            self.last_activity_ms = now_ms;
            if !is_down && !self.lalt_down {
                self.space_swallowed = false;
            }
            return HookAction::PassThrough;
        }

        if vk_code == VK_MENU_CODE {
            if !is_down {
                self.lalt_down = false;
                self.ralt_down = false;
                self.space_swallowed = false;
            }
            self.last_activity_ms = now_ms;
            return HookAction::PassThrough;
        }

        if vk_code == VK_ESCAPE_CODE {
            let alt_active = self.lalt_down || self.ralt_down || alt_physically_held;
            if is_down {
                if self.esc_swallowed {
                    self.last_activity_ms = now_ms;
                    return HookAction::Swallow;
                }
                if pill_visible && !alt_active && !other_modifier_held {
                    self.last_activity_ms = now_ms;
                    self.esc_swallowed = true;
                    let debounced = self.has_esc_triggered
                        && now_ms.saturating_sub(self.last_esc_trigger_ms) < DEBOUNCE_MS;
                    if !debounced {
                        self.last_esc_trigger_ms = now_ms;
                        self.has_esc_triggered = true;
                        return HookAction::SwallowAndStandbyAiden;
                    }
                    return HookAction::Swallow;
                }
                return HookAction::PassThrough;
            } else {
                if self.esc_swallowed {
                    self.esc_swallowed = false;
                    self.last_activity_ms = now_ms;
                    return HookAction::Swallow;
                }
                return HookAction::PassThrough;
            }
        }

        if vk_code == VK_SPACE_CODE {
            let alt_active = self.lalt_down || self.ralt_down || alt_physically_held;
            if is_down {
                if alt_active && !other_modifier_held {
                    self.last_activity_ms = now_ms;
                    if self.space_swallowed {
                        return HookAction::Swallow;
                    }
                    self.space_swallowed = true;
                    let debounced = self.has_triggered
                        && now_ms.saturating_sub(self.last_trigger_ms) < DEBOUNCE_MS;
                    if !debounced {
                        self.last_trigger_ms = now_ms;
                        self.has_triggered = true;
                        return HookAction::SwallowAndTriggerAiden;
                    }
                    return HookAction::Swallow;
                }
                return HookAction::PassThrough;
            } else {
                if self.space_swallowed {
                    self.space_swallowed = false;
                    self.last_activity_ms = now_ms;
                    return HookAction::Swallow;
                }
                return HookAction::PassThrough;
            }
        }

        if self.lalt_down || self.ralt_down {
            self.last_activity_ms = now_ms;
        }
        HookAction::PassThrough
    }
}

#[cfg(target_os = "windows")]
mod platform {
    use super::{
        HookAction, HotkeyEvent, WinKeyStateMachine, AIDEN_INJECTED_TAG, VK_ESCAPE_CODE,
        VK_SPACE_CODE,
    };
    use std::sync::{
        atomic::{AtomicBool, AtomicU32, Ordering},
        mpsc, Mutex, OnceLock,
    };
    use std::time::Instant;
    use windows::core::PCWSTR;
    use windows::Win32::{
        Foundation::{LPARAM, LRESULT, WPARAM},
        System::Threading::GetCurrentThreadId,
        UI::{
            Input::KeyboardAndMouse::{
                GetAsyncKeyState, SendInput, INPUT, INPUT_0, INPUT_KEYBOARD, KEYBDINPUT,
                KEYEVENTF_KEYUP, VIRTUAL_KEY, VK_CONTROL, VK_LMENU, VK_LWIN, VK_MENU, VK_RMENU,
                VK_RWIN, VK_SHIFT,
            },
            WindowsAndMessaging::{
                CallNextHookEx, DispatchMessageW, FindWindowW, GetMessageW, IsWindowVisible,
                PostThreadMessageW, SetWindowsHookExW, TranslateMessage, UnhookWindowsHookEx,
                KBDLLHOOKSTRUCT, LLKHF_INJECTED, MSG, WH_KEYBOARD_LL, WM_KEYDOWN, WM_KEYUP,
                WM_QUIT, WM_SYSKEYDOWN, WM_SYSKEYUP,
            },
        },
    };

    static USER_ENABLED: AtomicBool = AtomicBool::new(true);
    static ENGINE_PAUSED: AtomicBool = AtomicBool::new(false);
    static PILL_VISIBLE: AtomicBool = AtomicBool::new(false);
    static HOOK_THREAD_ID: AtomicU32 = AtomicU32::new(0);
    static START_INSTANT: OnceLock<Instant> = OnceLock::new();
    static STATE_MACHINE: Mutex<WinKeyStateMachine> = Mutex::new(WinKeyStateMachine::new());
    static WORKER_TX: OnceLock<Mutex<Option<mpsc::Sender<HotkeyEvent>>>> = OnceLock::new();

    fn now_ms() -> u64 {
        let start = START_INSTANT.get_or_init(Instant::now);
        start.elapsed().as_millis() as u64
    }

    fn hook_active() -> bool {
        USER_ENABLED.load(Ordering::Acquire) && !ENGINE_PAUSED.load(Ordering::Acquire)
    }

    fn is_native_hud_visible() -> bool {
        // UTF-16 null-terminated "AidenGlassHudWindowClass"
        static HUD_CLASS_W: OnceLock<Vec<u16>> = OnceLock::new();
        let cls = HUD_CLASS_W.get_or_init(|| {
            "AidenGlassHudWindowClass\0".encode_utf16().collect()
        });
        unsafe {
            match FindWindowW(PCWSTR(cls.as_ptr()), PCWSTR::null()) {
                Ok(hwnd) if !hwnd.0.is_null() => IsWindowVisible(hwnd).as_bool(),
                _ => false,
            }
        }
    }

    fn alt_is_physically_held() -> bool {
        unsafe {
            let is_down = |vk: VIRTUAL_KEY| ((GetAsyncKeyState(vk.0 as i32) as u16) & 0x8000) != 0;
            is_down(VK_LMENU) || is_down(VK_RMENU) || is_down(VK_MENU)
        }
    }

    fn other_modifier_is_held() -> bool {
        unsafe {
            let is_down = |vk: VIRTUAL_KEY| ((GetAsyncKeyState(vk.0 as i32) as u16) & 0x8000) != 0;
            is_down(VK_CONTROL) || is_down(VK_SHIFT) || is_down(VK_LWIN) || is_down(VK_RWIN)
        }
    }

    fn dispatch_worker(ev: HotkeyEvent) {
        if let Some(lock) = WORKER_TX.get() {
            if let Ok(guard) = lock.try_lock() {
                if let Some(ref tx) = *guard {
                    let _ = tx.send(ev);
                }
            }
        }
    }

    /// Injects a benign unassigned VK (`0xFF`) key-up event while `Alt` is held so Windows
    /// treats the held `Alt` key as part of an answered chord and never focuses the menu bar on `Alt` up.
    fn send_alt_chord_suppressor() {
        let dummy = INPUT {
            r#type: INPUT_KEYBOARD,
            Anonymous: INPUT_0 {
                ki: KEYBDINPUT {
                    wVk: VIRTUAL_KEY(0xFF),
                    wScan: 0,
                    dwFlags: KEYEVENTF_KEYUP,
                    time: 0,
                    dwExtraInfo: AIDEN_INJECTED_TAG,
                },
            },
        };
        unsafe {
            let _ = SendInput(&[dummy], std::mem::size_of::<INPUT>() as i32);
        }
    }

    unsafe extern "system" fn low_level_keyboard_proc(
        n_code: i32,
        w_param: WPARAM,
        l_param: LPARAM,
    ) -> LRESULT {
        if n_code >= 0 && hook_active() && l_param.0 != 0 {
            let msg = w_param.0 as u32;
            let is_down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
            let is_up = msg == WM_KEYUP || msg == WM_SYSKEYUP;

            if is_down || is_up {
                let kb = unsafe { &*(l_param.0 as *const KBDLLHOOKSTRUCT) };
                let is_injected = (kb.flags.0 & LLKHF_INJECTED.0) != 0
                    || kb.dwExtraInfo == AIDEN_INJECTED_TAG;

                if !is_injected {
                    let (alt_held, other_mod) =
                        if is_down && (kb.vkCode == VK_SPACE_CODE || kb.vkCode == VK_ESCAPE_CODE) {
                            (alt_is_physically_held(), other_modifier_is_held())
                        } else {
                            (false, false)
                        };
                    let pill_visible = PILL_VISIBLE.load(Ordering::Acquire)
                        || (kb.vkCode == VK_ESCAPE_CODE && is_native_hud_visible());

                    let action = if let Ok(mut sm) = STATE_MACHINE.try_lock() {
                        sm.on_key_event(
                            kb.vkCode,
                            is_down,
                            false,
                            alt_held,
                            other_mod,
                            pill_visible,
                            now_ms(),
                        )
                    } else {
                        HookAction::PassThrough
                    };

                    match action {
                        HookAction::Swallow => {
                            return LRESULT(1);
                        }
                        HookAction::SwallowAndTriggerAiden => {
                            send_alt_chord_suppressor();
                            dispatch_worker(HotkeyEvent::Toggle);
                            return LRESULT(1);
                        }
                        HookAction::SwallowAndStandbyAiden => {
                            dispatch_worker(HotkeyEvent::Standby);
                            return LRESULT(1);
                        }
                        HookAction::PassThrough => {}
                    }
                }
            }
        }

        unsafe { CallNextHookEx(None, n_code, w_param, l_param) }
    }

    pub fn set_enabled(enabled: bool) {
        USER_ENABLED.store(enabled, Ordering::Release);
        if !enabled {
            if let Ok(mut sm) = STATE_MACHINE.lock() {
                sm.reset();
            }
        }
    }

    pub fn is_enabled() -> bool {
        USER_ENABLED.load(Ordering::Acquire)
    }

    pub fn set_pill_visible(visible: bool) {
        PILL_VISIBLE.store(visible, Ordering::Release);
    }

    pub fn set_engine_paused(paused: bool) {
        ENGINE_PAUSED.store(paused, Ordering::Release);
        if paused {
            PILL_VISIBLE.store(false, Ordering::Release);
            if let Ok(mut sm) = STATE_MACHINE.lock() {
                sm.reset();
            }
        }
    }

    pub fn stop_hook() {
        USER_ENABLED.store(false, Ordering::Release);
        PILL_VISIBLE.store(false, Ordering::Release);
        let tid = HOOK_THREAD_ID.swap(0, Ordering::SeqCst);
        if tid != 0 {
            unsafe {
                let _ = PostThreadMessageW(tid, WM_QUIT, WPARAM(0), LPARAM(0));
            }
        }
    }

    pub fn start_hook<F>(on_trigger: F)
    where
        F: Fn(HotkeyEvent) + Send + 'static,
    {
        let _ = START_INSTANT.get_or_init(Instant::now);
        let (tx, rx) = mpsc::channel::<HotkeyEvent>();

        let holder = WORKER_TX.get_or_init(|| Mutex::new(None));
        if let Ok(mut guard) = holder.lock() {
            *guard = Some(tx);
        }

        // Dedicated worker thread runs Tauri toggle/standby completely off the hook thread
        std::thread::spawn(move || {
            while let Ok(ev) = rx.recv() {
                on_trigger(ev);
            }
        });

        // Dedicated Win32 message-pump thread owns WH_KEYBOARD_LL
        std::thread::spawn(move || unsafe {
            let tid = GetCurrentThreadId();
            HOOK_THREAD_ID.store(tid, Ordering::SeqCst);

            let Ok(hook) = SetWindowsHookExW(WH_KEYBOARD_LL, Some(low_level_keyboard_proc), None, 0)
            else {
                eprintln!("[WIN_HOTKEY] Failed to install WH_KEYBOARD_LL hook.");
                HOOK_THREAD_ID.store(0, Ordering::SeqCst);
                return;
            };

            println!("[WIN_HOTKEY] Installed Alt+Space global shortcut hook.");

            let mut msg = MSG::default();
            while GetMessageW(&mut msg, None, 0, 0).as_bool() {
                let _ = TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }

            let _ = UnhookWindowsHookEx(hook);
            HOOK_THREAD_ID.store(0, Ordering::SeqCst);
            println!("[WIN_HOTKEY] Unhooked Alt+Space shortcut hook cleanly.");
        });
    }
}

#[cfg(target_os = "windows")]
pub use platform::{
    is_enabled, set_enabled, set_engine_paused, set_pill_visible, start_hook, stop_hook,
};

#[cfg(not(target_os = "windows"))]
pub fn set_enabled(_enabled: bool) {}
#[cfg(not(target_os = "windows"))]
pub fn is_enabled() -> bool {
    false
}
#[cfg(not(target_os = "windows"))]
pub fn set_engine_paused(_paused: bool) {}
#[cfg(not(target_os = "windows"))]
pub fn set_pill_visible(_visible: bool) {}
#[cfg(not(target_os = "windows"))]
pub fn stop_hook() {}
#[cfg(not(target_os = "windows"))]
pub fn start_hook<F>(_on_trigger: F)
where
    F: Fn(HotkeyEvent) + Send + 'static,
{
}

#[cfg(test)]
mod tests {
    use super::{
        HookAction, WinKeyStateMachine, VK_ESCAPE_CODE, VK_LMENU_CODE, VK_RMENU_CODE,
        VK_SPACE_CODE,
    };

    const VK_TAB: u32 = 0x09;
    const VK_F4: u32 = 0x73;
    const VK_LSHIFT: u32 = 0xA0;

    #[test]
    fn alt_space_swallows_space_and_triggers_aiden_while_alt_passes_through() {
        let mut sm = WinKeyStateMachine::new();
        assert_eq!(
            sm.on_key_event(VK_LMENU_CODE, true, false, false, false, false, 100),
            HookAction::PassThrough
        );
        assert_eq!(
            sm.on_key_event(VK_SPACE_CODE, true, false, true, false, false, 130),
            HookAction::SwallowAndTriggerAiden
        );
        // Auto-repeat while holding Space remains swallowed
        assert_eq!(
            sm.on_key_event(VK_SPACE_CODE, true, false, true, false, true, 160),
            HookAction::Swallow
        );
        assert_eq!(
            sm.on_key_event(VK_SPACE_CODE, false, false, true, false, true, 200),
            HookAction::Swallow
        );
        assert_eq!(
            sm.on_key_event(VK_LMENU_CODE, false, false, false, false, true, 240),
            HookAction::PassThrough
        );
    }

    #[test]
    fn solo_alt_and_other_alt_combos_pass_through_natively() {
        let mut sm = WinKeyStateMachine::new();
        // Solo Left Alt tap
        assert_eq!(
            sm.on_key_event(VK_LMENU_CODE, true, false, false, false, false, 100),
            HookAction::PassThrough
        );
        assert_eq!(
            sm.on_key_event(VK_LMENU_CODE, false, false, false, false, false, 150),
            HookAction::PassThrough
        );

        // Alt + Tab, Alt + F4, Alt + Shift
        assert_eq!(
            sm.on_key_event(VK_LMENU_CODE, true, false, false, false, false, 300),
            HookAction::PassThrough
        );
        assert_eq!(
            sm.on_key_event(VK_TAB, true, false, true, false, false, 320),
            HookAction::PassThrough
        );
        assert_eq!(
            sm.on_key_event(VK_F4, true, false, true, false, false, 360),
            HookAction::PassThrough
        );
        assert_eq!(
            sm.on_key_event(VK_LSHIFT, true, false, true, false, false, 400),
            HookAction::PassThrough
        );
        assert_eq!(
            sm.on_key_event(VK_LMENU_CODE, false, false, false, false, false, 460),
            HookAction::PassThrough
        );

        // Ctrl+Alt+Space / AltGr+Space (other modifier held) passes through natively
        assert_eq!(
            sm.on_key_event(VK_LMENU_CODE, true, false, false, true, false, 700),
            HookAction::PassThrough
        );
        assert_eq!(
            sm.on_key_event(VK_SPACE_CODE, true, false, true, true, false, 730),
            HookAction::PassThrough
        );
        assert_eq!(
            sm.on_key_event(VK_SPACE_CODE, false, false, true, true, false, 760),
            HookAction::PassThrough
        );
    }

    #[test]
    fn right_alt_plus_space_and_debounce_work_cleanly() {
        let mut sm = WinKeyStateMachine::new();
        assert_eq!(
            sm.on_key_event(VK_RMENU_CODE, true, false, false, false, false, 500),
            HookAction::PassThrough
        );
        assert_eq!(
            sm.on_key_event(VK_SPACE_CODE, true, false, true, false, false, 530),
            HookAction::SwallowAndTriggerAiden
        );
        assert_eq!(
            sm.on_key_event(VK_SPACE_CODE, false, false, true, false, true, 560),
            HookAction::Swallow
        );

        // Rapid bounce < 160ms while Alt still held is swallowed without double trigger
        assert_eq!(
            sm.on_key_event(VK_SPACE_CODE, true, false, true, false, true, 600),
            HookAction::Swallow
        );
        assert_eq!(
            sm.on_key_event(VK_SPACE_CODE, false, false, true, false, true, 630),
            HookAction::Swallow
        );
        assert_eq!(
            sm.on_key_event(VK_RMENU_CODE, false, false, false, false, true, 660),
            HookAction::PassThrough
        );

        // Injected events always pass through
        assert_eq!(
            sm.on_key_event(VK_SPACE_CODE, true, true, true, false, true, 900),
            HookAction::PassThrough
        );
    }

    #[test]
    fn esc_triggers_standby_when_pill_visible_and_passes_through_when_hidden() {
        let mut sm = WinKeyStateMachine::new();
        // Pill hidden (asleep or standby): Esc passes through natively
        assert_eq!(
            sm.on_key_event(VK_ESCAPE_CODE, true, false, false, false, false, 100),
            HookAction::PassThrough
        );
        assert_eq!(
            sm.on_key_event(VK_ESCAPE_CODE, false, false, false, false, false, 130),
            HookAction::PassThrough
        );

        // Pill visible + Ctrl/Shift held (e.g. Ctrl+Shift+Esc): passes through natively
        assert_eq!(
            sm.on_key_event(VK_ESCAPE_CODE, true, false, false, true, true, 200),
            HookAction::PassThrough
        );
        assert_eq!(
            sm.on_key_event(VK_ESCAPE_CODE, false, false, false, true, true, 230),
            HookAction::PassThrough
        );

        // Pill visible + Alt held (Alt+Esc): passes through natively
        assert_eq!(
            sm.on_key_event(VK_ESCAPE_CODE, true, false, true, false, true, 300),
            HookAction::PassThrough
        );
        assert_eq!(
            sm.on_key_event(VK_ESCAPE_CODE, false, false, true, false, true, 330),
            HookAction::PassThrough
        );

        // Pill visible + bare Esc: swallows & triggers standby; key-up stays swallowed even after pill hides
        assert_eq!(
            sm.on_key_event(VK_ESCAPE_CODE, true, false, false, false, true, 400),
            HookAction::SwallowAndStandbyAiden
        );
        assert_eq!(
            sm.on_key_event(VK_ESCAPE_CODE, true, false, false, false, false, 430),
            HookAction::Swallow
        );
        assert_eq!(
            sm.on_key_event(VK_ESCAPE_CODE, false, false, false, false, false, 460),
            HookAction::Swallow
        );

        // Subsequent Esc while hidden passes through again
        assert_eq!(
            sm.on_key_event(VK_ESCAPE_CODE, true, false, false, false, false, 700),
            HookAction::PassThrough
        );
    }
}
