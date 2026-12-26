use std::io::Write;
use std::net::{SocketAddr, TcpStream};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::{
    atomic::{AtomicBool, AtomicU64, Ordering},
    Arc, Mutex,
};
use std::time::Duration;
#[cfg(target_os = "windows")]
use std::os::windows::process::CommandExt;

#[cfg(target_os = "windows")]
mod native_window;
mod toast_notify;
mod win_hotkey;

use tauri::{
    menu::{Menu, MenuItem, PredefinedMenuItem},
    tray::{MouseButton, MouseButtonState, TrayIconBuilder, TrayIconEvent},
    webview::{Color, NewWindowResponse, PageLoadEvent, Url, WebviewBuilder},
    AppHandle, Emitter, LogicalPosition, LogicalSize, Manager, PhysicalPosition, Position,
    WebviewUrl, WebviewWindow, WindowEvent,
};

#[cfg(target_os = "windows")]
const CREATE_NO_WINDOW: u32 = 0x08000000;

/// Keeps a process-wide Windows Job Object configured with
/// `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` so every spawned child (`aiden-hud.exe`,
/// Python backend, and any `agy.exe` worker) is terminated automatically by the
/// OS even if the terminal or launcher is abruptly closed.
#[cfg(target_os = "windows")]
fn assign_child_to_kill_job(child: &Child) {
    use std::os::windows::io::AsRawHandle;
    use std::sync::OnceLock;
    use windows::Win32::Foundation::HANDLE;
    use windows::Win32::System::JobObjects::{
        AssignProcessToJobObject, CreateJobObjectW, JobObjectExtendedLimitInformation,
        SetInformationJobObject, JOBOBJECT_EXTENDED_LIMIT_INFORMATION,
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE,
    };

    static JOB_HANDLE: OnceLock<Option<isize>> = OnceLock::new();
    let job_raw = *JOB_HANDLE.get_or_init(|| unsafe {
        let job = match CreateJobObjectW(None, None) {
            Ok(h) => h,
            Err(e) => {
                eprintln!("[JOB] Failed to create Windows Job Object: {}", e);
                return None;
            }
        };
        let mut info = JOBOBJECT_EXTENDED_LIMIT_INFORMATION::default();
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if let Err(e) = SetInformationJobObject(
            job,
            JobObjectExtendedLimitInformation,
            &info as *const _ as *const _,
            std::mem::size_of::<JOBOBJECT_EXTENDED_LIMIT_INFORMATION>() as u32,
        ) {
            eprintln!("[JOB] Failed to set KILL_ON_JOB_CLOSE on Job Object: {}", e);
            return None;
        }
        Some(job.0 as isize)
    });

    if let Some(raw) = job_raw {
        unsafe {
            let job = HANDLE(raw as *mut _);
            let proc_handle = HANDLE(child.as_raw_handle() as *mut _);
            if let Err(e) = AssignProcessToJobObject(job, proc_handle) {
                eprintln!(
                    "[JOB] Failed to assign PID {} to kill-on-close Job Object: {}",
                    child.id(),
                    e
                );
            }
        }
    }
}

struct BackendState(Mutex<Option<Child>>);
struct NativeHudState(Mutex<Option<Child>>);

#[cfg(target_os = "windows")]
const WM_AIDEN_TOGGLE: u32 = 0x8000 + 101;
#[cfg(target_os = "windows")]
const WM_AIDEN_HIDE: u32 = 0x8000 + 102;
#[cfg(target_os = "windows")]
const WM_AIDEN_SHOW: u32 = 0x8000 + 103;
#[cfg(target_os = "windows")]
const WM_AIDEN_SHUTDOWN: u32 = 0x8000 + 111;

fn find_native_hud_exe() -> Option<PathBuf> {
    if let Ok(exe_path) = std::env::current_exe() {
        if let Some(exe_dir) = exe_path.parent() {
            let bundled = [
                exe_dir.join("aiden-hud.exe"),
                exe_dir.join("resources").join("aiden-hud.exe"),
            ];
            for candidate in bundled {
                if candidate.exists() {
                    return Some(candidate);
                }
            }
        }
    }

    let mut roots: Vec<PathBuf> = Vec::new();
    if let Ok(cwd) = std::env::current_dir() {
        let mut dir = Some(cwd.as_path());
        while let Some(d) = dir {
            roots.push(d.to_path_buf());
            dir = d.parent();
        }
    }
    if let Ok(exe_path) = std::env::current_exe() {
        let mut dir = exe_path.parent();
        while let Some(d) = dir {
            roots.push(d.to_path_buf());
            dir = d.parent();
        }
    }

    for root in roots {
        let candidates = [
            root.join("native_ui").join("build").join("Release").join("aiden-hud.exe"),
            root.join("native_ui").join("build").join("Debug").join("aiden-hud.exe"),
            root.join("native_ui").join("build").join("aiden-hud.exe"),
        ];
        for candidate in candidates {
            if candidate.exists() {
                return Some(candidate);
            }
        }
    }
    None
}

#[cfg(target_os = "windows")]
fn find_native_hud_hwnd() -> Option<windows::Win32::Foundation::HWND> {
    use windows::core::w;
    use windows::Win32::UI::WindowsAndMessaging::FindWindowW;
    unsafe {
        let hwnd = FindWindowW(w!("AidenGlassHudWindowClass"), w!("AIDEN Glass HUD")).ok()?;
        if !hwnd.0.is_null() {
            Some(hwnd)
        } else {
            None
        }
    }
}

#[cfg(target_os = "windows")]
fn post_native_hud_message(msg: u32) -> bool {
    use windows::Win32::Foundation::{LPARAM, WPARAM};
    use windows::Win32::UI::WindowsAndMessaging::{AllowSetForegroundWindow, PostMessageW, ASFW_ANY};
    if let Some(hwnd) = find_native_hud_hwnd() {
        unsafe {
            let _ = AllowSetForegroundWindow(ASFW_ANY);
            PostMessageW(Some(hwnd), msg, WPARAM(0), LPARAM(0)).is_ok()
        }
    } else {
        false
    }
}

#[cfg(not(target_os = "windows"))]
fn post_native_hud_message(_msg: u32) -> bool {
    false
}

fn ensure_native_hud_running(hud_state: &NativeHudState) {
    #[cfg(target_os = "windows")]
    if find_native_hud_hwnd().is_some() {
        return;
    }

    if let Ok(mut guard) = hud_state.0.lock() {
        if let Some(child) = guard.as_mut() {
            if let Ok(None) = child.try_wait() {
                return;
            }
            *guard = None;
        }
        if let Some(exe) = find_native_hud_exe() {
            let mut cmd = Command::new(&exe);
            cmd.arg("--managed-by-launcher")
                .stdin(Stdio::null())
                .stdout(Stdio::null())
                .stderr(Stdio::null());
            #[cfg(target_os = "windows")]
            cmd.creation_flags(CREATE_NO_WINDOW);
            match cmd.spawn() {
                Ok(child) => {
                    #[cfg(target_os = "windows")]
                    assign_child_to_kill_job(&child);
                    println!("[HUD] Launched native C++ Direct3D glass pill (PID: {})", child.id());
                    *guard = Some(child);
                }
                Err(e) => {
                    eprintln!("[HUD] Failed to launch aiden-hud.exe: {}", e);
                }
            }
        } else {
            eprintln!("[HUD] Could not locate native aiden-hud.exe binary.");
        }
    }
}

fn stop_native_hud(hud_state: &NativeHudState) {
    #[cfg(target_os = "windows")]
    {
        let _ = post_native_hud_message(WM_AIDEN_SHUTDOWN);
    }
    if let Ok(mut guard) = hud_state.0.lock() {
        if let Some(mut child) = guard.take() {
            std::thread::sleep(Duration::from_millis(80));
            if let Ok(None) = child.try_wait() {
                let pid = child.id();
                kill_pid_tree(pid);
                let _ = child.kill();
            }
            let _ = child.wait();
        }
    }
}

struct TrayActivityState {
    status_item: Mutex<Option<MenuItem<tauri::Wry>>>,
    base_icon: Mutex<Option<tauri::image::Image<'static>>>,
    working_icon: Mutex<Option<tauri::image::Image<'static>>>,
    toast_icon_path: Mutex<Option<PathBuf>>,
    is_working: AtomicBool,
}

struct AidenBrowserState {
    generation: Arc<AtomicU64>,
    is_fullscreen: Arc<AtomicBool>,
    is_dark_mode: Arc<AtomicBool>,
}

struct PrevForegroundState(Mutex<Option<isize>>);

#[cfg(target_os = "windows")]
pub struct MorpherState(pub std::sync::Mutex<Option<native_window::WindowMorpher>>);
#[cfg(not(target_os = "windows"))]
pub struct MorpherState(pub std::sync::Mutex<Option<()>>);


fn find_bundled_engine() -> Option<PathBuf> {
    if let Ok(exe_path) = std::env::current_exe() {
        if let Some(exe_dir) = exe_path.parent() {
            let candidates = [
                exe_dir.join("aiden-engine").join("aiden-engine.exe"),
                exe_dir.join("resources").join("aiden-engine").join("aiden-engine.exe"),
                exe_dir.join("aiden-engine.exe"),
            ];
            for candidate in candidates {
                if candidate.exists() {
                    return Some(candidate);
                }
            }
        }
    }
    None
}

fn find_dev_python(script_name: &str) -> Option<(PathBuf, PathBuf)> {
    let mut candidates: Vec<PathBuf> = Vec::new();

    if let Ok(cwd) = std::env::current_dir() {
        let mut dir = Some(cwd.as_path());
        while let Some(d) = dir {
            candidates.push(d.to_path_buf());
            dir = d.parent();
        }
    }

    if let Ok(exe_path) = std::env::current_exe() {
        let mut dir = exe_path.parent();
        while let Some(d) = dir {
            candidates.push(d.to_path_buf());
            dir = d.parent();
        }
    }

    for root in candidates {
        let python_exe = root
            .join("backend")
            .join("venv")
            .join("Scripts")
            .join("python.exe");
        let script_path = root.join("backend").join(script_name);

        if python_exe.exists() && script_path.exists() {
            return Some((python_exe, script_path));
        }
    }
    None
}

fn build_backend_command(script_name: &str) -> Result<Command, String> {
    let use_bundled = if cfg!(debug_assertions) {
        find_dev_python(script_name).is_none() && find_bundled_engine().is_some()
    } else {
        find_bundled_engine().is_some()
    };

    if use_bundled {
        if let Some(engine_exe) = find_bundled_engine() {
            let mut cmd = Command::new(&engine_exe);
            if let Some(engine_dir) = engine_exe.parent() {
                cmd.current_dir(engine_dir);
            }
            if script_name != "main.py" {
                let mod_name = script_name.trim_end_matches(".py");
                cmd.arg("--cli-module").arg(mod_name);
            }
            return Ok(cmd);
        }
    }

    if let Some((python_exe, script_path)) = find_dev_python(script_name) {
        let mut cmd = Command::new(&python_exe);
        if let Some(backend_dir) = script_path.parent() {
            cmd.current_dir(backend_dir);
        }
        if script_name == "main.py" {
            cmd.arg("-u").arg(&script_path);
        } else {
            cmd.arg(&script_path);
        }
        return Ok(cmd);
    }

    Err(format!(
        "Could not locate bundled Aiden engine or Python environment for {}",
        script_name
    ))
}

fn is_port_8765_active() -> bool {
    if let Ok(addr) = "127.0.0.1:8765".parse::<SocketAddr>() {
        TcpStream::connect_timeout(&addr, Duration::from_millis(90)).is_ok()
    } else {
        false
    }
}

fn kill_pid_tree(pid: u32) {
    #[cfg(target_os = "windows")]
    {
        let mut kill_cmd = Command::new("taskkill");
        kill_cmd
            .args(["/F", "/T", "/PID", &pid.to_string()])
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .creation_flags(CREATE_NO_WINDOW);
        let _ = kill_cmd.status();
    }
}

fn stop_all_aiden_processes(state: &BackendState) {
    if let Ok(mut guard) = state.0.lock() {
        if let Some(mut child) = guard.take() {
            let pid = child.id();
            kill_pid_tree(pid);
            let _ = child.kill();
            let _ = child.wait();
        }
    }

    // Also terminate any external main.py instance holding port 8765
    #[cfg(target_os = "windows")]
    if is_port_8765_active() {
        let mut ps_cmd = Command::new("powershell");
        ps_cmd
            .args([
                "-NoProfile",
                "-NonInteractive",
                "-Command",
                "Get-NetTCPConnection -LocalPort 8765 -ErrorAction SilentlyContinue | Select-Object -ExpandProperty OwningProcess -Unique | ForEach-Object { Stop-Process -Id $_ -Force -ErrorAction SilentlyContinue }",
            ])
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .creation_flags(CREATE_NO_WINDOW);
        let _ = ps_cmd.status();
    }
}

fn spawn_aiden_backend(state: &BackendState) -> Result<u32, String> {
    let mut cmd = build_backend_command("main.py")?;
    cmd.stdin(Stdio::null());

    if cfg!(debug_assertions) {
        cmd.stdout(Stdio::inherit())
            .stderr(Stdio::inherit());
    } else {
        cmd.stdout(Stdio::null())
            .stderr(Stdio::null());
    }

    #[cfg(target_os = "windows")]
    cmd.creation_flags(CREATE_NO_WINDOW);

    let child = cmd
        .spawn()
        .map_err(|e| format!("Failed to boot Aiden backend (main.py): {}", e))?;
    #[cfg(target_os = "windows")]
    assign_child_to_kill_job(&child);
    let pid = child.id();

    if let Ok(mut guard) = state.0.lock() {
        *guard = Some(child);
    }

    Ok(pid)
}

fn is_tracked_backend_alive(state: &BackendState) -> bool {
    if let Ok(mut guard) = state.0.lock() {
        if let Some(child) = guard.as_mut() {
            match child.try_wait() {
                Ok(None) => return true,
                _ => {
                    *guard = None;
                }
            }
        }
    }
    false
}

fn reset_chat_pill_on_stop(app: &AppHandle) {
    close_inbuilt_browser_internal(app);
    apply_tray_activity_state(app, false, None);
    let hud_state = app.state::<NativeHudState>();
    stop_native_hud(&hud_state);
    #[cfg(target_os = "windows")]
    {
        let morph_state = app.state::<MorpherState>();
        if let Ok(guard) = morph_state.0.lock() {
            if let Some(morpher) = guard.as_ref() {
                morpher.set_awake_flag(false);
            }
        }
    }
    win_hotkey::set_pill_visible(false);
    if let Some(pill_win) = app.get_webview_window("chat_pill") {
        let _ = pill_win.set_ignore_cursor_events(true);
        let _ = pill_win.hide();
        let _ = pill_win.set_size(LogicalSize::new(466.0, 60.0));
    }
    let _ = app.emit(
        "chat-pill-sync",
        serde_json::json!({
            "isAwake": false,
            "backendOnline": false,
            "reply": serde_json::Value::Null,
        }),
    );
}

fn perform_boot_aiden(app: &AppHandle, state: &BackendState) -> Result<serde_json::Value, String> {
    win_hotkey::set_engine_paused(false);
    let hud_state = app.state::<NativeHudState>();
    ensure_native_hud_running(&hud_state);
    if is_tracked_backend_alive(state) || is_port_8765_active() {
        return Ok(serde_json::json!({
            "ok": true,
            "running": true,
            "status": "already_running",
            "message": "Aiden is already active in the background."
        }));
    }

    let pid = spawn_aiden_backend(state)?;
    Ok(serde_json::json!({
        "ok": true,
        "running": true,
        "pid": pid,
        "status": "booted",
        "message": "Aiden booted in sleep mode."
    }))
}

fn perform_shutdown_aiden(app: &AppHandle, state: &BackendState) -> serde_json::Value {
    win_hotkey::set_engine_paused(true);
    stop_all_aiden_processes(state);
    reset_chat_pill_on_stop(app);

    serde_json::json!({
        "ok": true,
        "running": false,
        "status": "stopped",
        "message": "Aiden has been shut down completely."
    })
}

fn perform_restart_aiden(app: &AppHandle, state: &BackendState) -> Result<serde_json::Value, String> {
    win_hotkey::set_engine_paused(false);
    stop_all_aiden_processes(state);
    reset_chat_pill_on_stop(app);

    std::thread::sleep(Duration::from_millis(400));

    let pid = spawn_aiden_backend(state)?;
    let hud_state = app.state::<NativeHudState>();
    ensure_native_hud_running(&hud_state);
    Ok(serde_json::json!({
        "ok": true,
        "running": true,
        "pid": pid,
        "status": "restarted",
        "message": "Aiden restarted in sleep mode."
    }))
}

#[tauri::command]
async fn boot_aiden(app: AppHandle) -> Result<serde_json::Value, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let state = app.state::<BackendState>();
        perform_boot_aiden(&app, &state)
    })
    .await
    .map_err(|e| format!("Boot background task error: {}", e))?
}

#[tauri::command]
async fn shutdown_aiden(app: AppHandle) -> Result<serde_json::Value, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let state = app.state::<BackendState>();
        Ok(perform_shutdown_aiden(&app, &state))
    })
    .await
    .map_err(|e| format!("Shutdown background task error: {}", e))?
}

#[tauri::command]
async fn restart_aiden(app: AppHandle) -> Result<serde_json::Value, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let state = app.state::<BackendState>();
        perform_restart_aiden(&app, &state)
    })
    .await
    .map_err(|e| format!("Restart background task error: {}", e))?
}

#[tauri::command]
async fn get_aiden_status(app: AppHandle) -> Result<serde_json::Value, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let state = app.state::<BackendState>();
        let tracked_alive = is_tracked_backend_alive(&state);
        let ws_online = is_port_8765_active();
        Ok(serde_json::json!({
            "running": tracked_alive || ws_online,
            "wsOnline": ws_online
        }))
    })
    .await
    .map_err(|e| format!("Status background task error: {}", e))?
}

#[tauri::command]
async fn get_windows_accent_color() -> Result<String, String> {
    tauri::async_runtime::spawn_blocking(move || {
        #[cfg(target_os = "windows")]
        {
            let mut cmd = Command::new("reg");
            cmd.args(["query", "HKCU\\Software\\Microsoft\\Windows\\DWM", "/v", "AccentColor"])
                .stdout(Stdio::piped())
                .stderr(Stdio::null());
            cmd.creation_flags(CREATE_NO_WINDOW);
            if let Ok(output) = cmd.output() {
                let text = String::from_utf8_lossy(&output.stdout);
                for line in text.lines() {
                    if line.contains("AccentColor") && line.contains("REG_DWORD") {
                        if let Some(hex_part) = line.split_whitespace().last() {
                            let clean = hex_part.trim_start_matches("0x");
                            if let Ok(val) = u32::from_str_radix(clean, 16) {
                                let r = val & 0xFF;
                                let g = (val >> 8) & 0xFF;
                                let b = (val >> 16) & 0xFF;
                                return Ok(format!("#{:02x}{:02x}{:02x}", r, g, b));
                            }
                        }
                    }
                }
            }
        }
        Ok("#258292".to_string())
    })
    .await
    .map_err(|e| format!("Accent color background task error: {}", e))?
}

#[tauri::command]
async fn save_openai_key(api_key: String) -> Result<String, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let trimmed = api_key.trim();
        if trimmed.is_empty() {
            return Err("API key cannot be empty.".to_string());
        }

        let mut cmd = build_backend_command("auth_manager.py")?;
        cmd.arg("--save-stdin")
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());

        #[cfg(target_os = "windows")]
        cmd.creation_flags(CREATE_NO_WINDOW);

        let mut child = cmd
            .spawn()
            .map_err(|e| format!("Failed to launch backend auth manager: {}", e))?;

        if let Some(mut stdin) = child.stdin.take() {
            stdin
                .write_all(trimmed.as_bytes())
                .map_err(|e| format!("Failed to pass API key to backend: {}", e))?;
        }

        let output = child
            .wait_with_output()
            .map_err(|e| format!("Failed waiting for backend auth manager: {}", e))?;

        if output.status.success() {
            Ok("API Key saved to Windows Credential Manager.".to_string())
        } else {
            let stderr = String::from_utf8_lossy(&output.stderr).to_string();
            let stdout = String::from_utf8_lossy(&output.stdout).to_string();
            Err(format!(
                "Backend failed to save key: {} {}",
                stdout.trim(),
                stderr.trim()
            ))
        }
    })
    .await
    .map_err(|e| format!("Save API key background task error: {}", e))?
}

#[tauri::command]
async fn check_openai_key() -> Result<bool, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let mut cmd = build_backend_command("auth_manager.py")?;
        cmd.arg("--check")
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());

        #[cfg(target_os = "windows")]
        cmd.creation_flags(CREATE_NO_WINDOW);

        let output = cmd
            .output()
            .map_err(|e| format!("Failed to check key status: {}", e))?;

        if output.status.success() {
            let stdout = String::from_utf8_lossy(&output.stdout);
            if let Ok(parsed) = serde_json::from_str::<serde_json::Value>(&stdout) {
                if let Some(has_key) = parsed.get("has_key").and_then(|v| v.as_bool()) {
                    return Ok(has_key);
                }
            }
            Ok(false)
        } else {
            Ok(false)
        }
    })
    .await
    .map_err(|e| format!("Check API key background task error: {}", e))?
}

#[tauri::command]
async fn save_gemini_key(api_key: String) -> Result<String, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let trimmed = api_key.trim();
        if trimmed.is_empty() {
            return Err("Gemini API key cannot be empty.".to_string());
        }

        let mut cmd = build_backend_command("auth_manager.py")?;
        cmd.arg("--save-gemini-stdin")
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());

        #[cfg(target_os = "windows")]
        cmd.creation_flags(CREATE_NO_WINDOW);

        let mut child = cmd
            .spawn()
            .map_err(|e| format!("Failed to launch backend auth manager: {}", e))?;

        if let Some(mut stdin) = child.stdin.take() {
            stdin
                .write_all(trimmed.as_bytes())
                .map_err(|e| format!("Failed to pass Gemini API key to backend: {}", e))?;
        }

        let output = child
            .wait_with_output()
            .map_err(|e| format!("Failed waiting for backend auth manager: {}", e))?;

        if output.status.success() {
            Ok("Gemini API Key saved to Windows Credential Manager.".to_string())
        } else {
            let stderr = String::from_utf8_lossy(&output.stderr).to_string();
            let stdout = String::from_utf8_lossy(&output.stdout).to_string();
            Err(format!(
                "Backend failed to save Gemini key: {} {}",
                stdout.trim(),
                stderr.trim()
            ))
        }
    })
    .await
    .map_err(|e| format!("Save Gemini API key background task error: {}", e))?
}

#[tauri::command]
async fn check_gemini_key() -> Result<bool, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let mut cmd = build_backend_command("auth_manager.py")?;
        cmd.arg("--check-gemini")
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());

        #[cfg(target_os = "windows")]
        cmd.creation_flags(CREATE_NO_WINDOW);

        let output = cmd
            .output()
            .map_err(|e| format!("Failed to check Gemini key status: {}", e))?;

        if output.status.success() {
            let stdout = String::from_utf8_lossy(&output.stdout);
            if let Ok(parsed) = serde_json::from_str::<serde_json::Value>(&stdout) {
                if let Some(has_key) = parsed.get("has_key").and_then(|v| v.as_bool()) {
                    return Ok(has_key);
                }
            }
            Ok(false)
        } else {
            Ok(false)
        }
    })
    .await
    .map_err(|e| format!("Check Gemini API key background task error: {}", e))?
}

#[tauri::command]
async fn save_gmail_credentials(email: String, app_password: String) -> Result<String, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let clean_email = email.trim();
        let clean_pwd = app_password.trim().replace(" ", "");
        if clean_email.is_empty() || clean_pwd.is_empty() {
            return Err("Email and App Password cannot be empty.".to_string());
        }

        let payload = serde_json::json!({
            "email": clean_email,
            "app_password": clean_pwd,
        });

        let mut cmd = build_backend_command("auth_manager.py")?;
        cmd.arg("--save-gmail-stdin")
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());

        #[cfg(target_os = "windows")]
        cmd.creation_flags(CREATE_NO_WINDOW);

        let mut child = cmd
            .spawn()
            .map_err(|e| format!("Failed to launch backend auth manager: {}", e))?;

        if let Some(mut stdin) = child.stdin.take() {
            stdin
                .write_all(payload.to_string().as_bytes())
                .map_err(|e| format!("Failed to pass Gmail credentials to backend: {}", e))?;
        }

        let output = child
            .wait_with_output()
            .map_err(|e| format!("Failed waiting for backend auth manager: {}", e))?;

        if output.status.success() {
            Ok("Gmail credentials saved to Windows Credential Manager.".to_string())
        } else {
            let stderr = String::from_utf8_lossy(&output.stderr).to_string();
            let stdout = String::from_utf8_lossy(&output.stdout).to_string();
            Err(format!("Backend failed to save Gmail credentials: {} {}", stdout.trim(), stderr.trim()))
        }
    })
    .await
    .map_err(|e| format!("Save Gmail credentials background task error: {}", e))?
}

#[tauri::command]
async fn get_gmail_status() -> Result<serde_json::Value, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let mut cmd = build_backend_command("auth_manager.py")?;
        cmd.arg("--get-gmail")
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());

        #[cfg(target_os = "windows")]
        cmd.creation_flags(CREATE_NO_WINDOW);

        let output = cmd
            .output()
            .map_err(|e| format!("Failed to check Gmail status: {}", e))?;

        if output.status.success() {
            let stdout = String::from_utf8_lossy(&output.stdout);
            if let Ok(parsed) = serde_json::from_str::<serde_json::Value>(&stdout) {
                return Ok(parsed);
            }
        }
        Ok(serde_json::json!({ "has_credentials": false, "email": "" }))
    })
    .await
    .map_err(|e| format!("Gmail status background task error: {}", e))?
}

#[tauri::command]
async fn get_calendar_status() -> Result<serde_json::Value, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let mut cmd = build_backend_command("auth_manager.py")?;
        cmd.arg("--get-calendar")
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());

        #[cfg(target_os = "windows")]
        cmd.creation_flags(CREATE_NO_WINDOW);

        let output = cmd
            .output()
            .map_err(|e| format!("Failed to check Calendar status: {}", e))?;

        if output.status.success() {
            let stdout = String::from_utf8_lossy(&output.stdout);
            if let Ok(parsed) = serde_json::from_str::<serde_json::Value>(&stdout) {
                return Ok(parsed);
            }
        }
        Ok(serde_json::json!({
            "ok": false,
            "has_token": false,
            "has_client_config": false,
            "email": "",
            "client_source": "none"
        }))
    })
    .await
    .map_err(|e| format!("Calendar status background task error: {}", e))?
}

#[tauri::command]
async fn start_calendar_oauth() -> Result<serde_json::Value, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let mut cmd = build_backend_command("auth_manager.py")?;
        cmd.arg("--calendar-oauth")
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());

        #[cfg(target_os = "windows")]
        cmd.creation_flags(CREATE_NO_WINDOW);

        let output = cmd
            .output()
            .map_err(|e| format!("Failed to run Calendar OAuth: {}", e))?;

        let stdout = String::from_utf8_lossy(&output.stdout);
        if output.status.success() {
            if let Ok(parsed) = serde_json::from_str::<serde_json::Value>(&stdout) {
                return Ok(parsed);
            }
            Ok(serde_json::json!({ "ok": true }))
        } else {
            let stderr = String::from_utf8_lossy(&output.stderr);
            if let Ok(parsed) = serde_json::from_str::<serde_json::Value>(&stdout) {
                return Ok(parsed);
            }
            Err(format!("OAuth failed: {} {}", stdout.trim(), stderr.trim()))
        }
    })
    .await
    .map_err(|e| format!("OAuth background task error: {}", e))?
}

#[tauri::command]
async fn save_calendar_client_credentials(client_id: String, client_secret: String) -> Result<String, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let clean_cid = client_id.trim();
        let clean_sec = client_secret.trim();
        if clean_cid.is_empty() || clean_sec.is_empty() {
            return Err("Client ID and Client Secret cannot be empty.".to_string());
        }

        let payload = serde_json::json!({
            "client_id": clean_cid,
            "client_secret": clean_sec,
        });

        let mut cmd = build_backend_command("auth_manager.py")?;
        cmd.arg("--save-calendar-client-stdin")
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());

        #[cfg(target_os = "windows")]
        cmd.creation_flags(CREATE_NO_WINDOW);

        let mut child = cmd
            .spawn()
            .map_err(|e| format!("Failed to launch backend auth manager: {}", e))?;

        if let Some(mut stdin) = child.stdin.take() {
            stdin
                .write_all(payload.to_string().as_bytes())
                .map_err(|e| format!("Failed to pass custom credentials to backend: {}", e))?;
        }

        let output = child
            .wait_with_output()
            .map_err(|e| format!("Failed waiting for backend auth manager: {}", e))?;

        if output.status.success() {
            Ok("Custom Google Cloud credentials saved to Windows Credential Manager.".to_string())
        } else {
            let stderr = String::from_utf8_lossy(&output.stderr).to_string();
            let stdout = String::from_utf8_lossy(&output.stdout).to_string();
            Err(format!("Backend failed to save custom credentials: {} {}", stdout.trim(), stderr.trim()))
        }
    })
    .await
    .map_err(|e| format!("Save Calendar credentials background task error: {}", e))?
}

#[tauri::command]
async fn disconnect_calendar() -> Result<String, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let mut cmd = build_backend_command("auth_manager.py")?;
        cmd.arg("--delete-calendar")
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());

        #[cfg(target_os = "windows")]
        cmd.creation_flags(CREATE_NO_WINDOW);

        let output = cmd
            .output()
            .map_err(|e| format!("Failed to disconnect calendar: {}", e))?;

        if output.status.success() {
            Ok("Google Calendar disconnected successfully.".to_string())
        } else {
            let stderr = String::from_utf8_lossy(&output.stderr).to_string();
            Err(format!("Failed to disconnect calendar: {}", stderr.trim()))
        }
    })
    .await
    .map_err(|e| format!("Disconnect Calendar background task error: {}", e))?
}

#[tauri::command]
async fn delete_calendar_client_credentials() -> Result<String, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let mut cmd = build_backend_command("auth_manager.py")?;
        cmd.arg("--delete-calendar-client")
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());

        #[cfg(target_os = "windows")]
        cmd.creation_flags(CREATE_NO_WINDOW);

        let output = cmd
            .output()
            .map_err(|e| format!("Failed to remove custom credentials: {}", e))?;

        if output.status.success() {
            Ok("Custom credentials removed successfully.".to_string())
        } else {
            let stderr = String::from_utf8_lossy(&output.stderr).to_string();
            Err(format!("Failed to remove custom credentials: {}", stderr.trim()))
        }
    })
    .await
    .map_err(|e| format!("Delete Calendar credentials background task error: {}", e))?
}

#[tauri::command]
async fn get_spotify_status() -> Result<serde_json::Value, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let mut cmd = build_backend_command("auth_manager.py")?;
        cmd.arg("--get-spotify")
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());

        #[cfg(target_os = "windows")]
        cmd.creation_flags(CREATE_NO_WINDOW);

        let output = cmd
            .output()
            .map_err(|e| format!("Failed to check Spotify status: {}", e))?;

        if output.status.success() {
            let stdout = String::from_utf8_lossy(&output.stdout);
            if let Ok(parsed) = serde_json::from_str::<serde_json::Value>(&stdout) {
                return Ok(parsed);
            }
        }
        Ok(serde_json::json!({
            "ok": false,
            "has_token": false,
            "has_client_config": false,
            "display_name": "",
            "email": "",
            "product": "",
            "client_source": "none"
        }))
    })
    .await
    .map_err(|e| format!("Spotify status background task error: {}", e))?
}

#[tauri::command]
async fn start_spotify_oauth() -> Result<serde_json::Value, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let mut cmd = build_backend_command("auth_manager.py")?;
        cmd.arg("--spotify-oauth")
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());

        #[cfg(target_os = "windows")]
        cmd.creation_flags(CREATE_NO_WINDOW);

        let output = cmd
            .output()
            .map_err(|e| format!("Failed to run Spotify OAuth: {}", e))?;

        let stdout = String::from_utf8_lossy(&output.stdout);
        if output.status.success() {
            if let Ok(parsed) = serde_json::from_str::<serde_json::Value>(&stdout) {
                return Ok(parsed);
            }
            Ok(serde_json::json!({ "ok": true }))
        } else {
            let stderr = String::from_utf8_lossy(&output.stderr);
            if let Ok(parsed) = serde_json::from_str::<serde_json::Value>(&stdout) {
                return Ok(parsed);
            }
            Err(format!("Spotify OAuth failed: {} {}", stdout.trim(), stderr.trim()))
        }
    })
    .await
    .map_err(|e| format!("Spotify OAuth background task error: {}", e))?
}

#[tauri::command]
async fn save_spotify_client_credentials(client_id: String, client_secret: String) -> Result<String, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let clean_cid = client_id.trim();
        let clean_sec = client_secret.trim();
        if clean_cid.is_empty() || clean_sec.is_empty() {
            return Err("Client ID and Client Secret cannot be empty.".to_string());
        }

        let payload = serde_json::json!({
            "client_id": clean_cid,
            "client_secret": clean_sec,
        });

        let mut cmd = build_backend_command("auth_manager.py")?;
        cmd.arg("--save-spotify-client-stdin")
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());

        #[cfg(target_os = "windows")]
        cmd.creation_flags(CREATE_NO_WINDOW);

        let mut child = cmd
            .spawn()
            .map_err(|e| format!("Failed to launch backend auth manager: {}", e))?;

        if let Some(mut stdin) = child.stdin.take() {
            stdin
                .write_all(payload.to_string().as_bytes())
                .map_err(|e| format!("Failed to pass Spotify credentials to backend: {}", e))?;
        }

        let output = child
            .wait_with_output()
            .map_err(|e| format!("Failed waiting for backend auth manager: {}", e))?;

        if output.status.success() {
            Ok("Custom Spotify Developer credentials saved to Windows Credential Manager.".to_string())
        } else {
            let stderr = String::from_utf8_lossy(&output.stderr).to_string();
            let stdout = String::from_utf8_lossy(&output.stdout).to_string();
            Err(format!("Backend failed to save custom Spotify credentials: {} {}", stdout.trim(), stderr.trim()))
        }
    })
    .await
    .map_err(|e| format!("Save Spotify credentials background task error: {}", e))?
}

#[tauri::command]
async fn disconnect_spotify() -> Result<String, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let mut cmd = build_backend_command("auth_manager.py")?;
        cmd.arg("--disconnect-spotify")
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());

        #[cfg(target_os = "windows")]
        cmd.creation_flags(CREATE_NO_WINDOW);

        let output = cmd
            .output()
            .map_err(|e| format!("Failed to disconnect Spotify: {}", e))?;

        if output.status.success() {
            Ok("Spotify disconnected successfully.".to_string())
        } else {
            let stderr = String::from_utf8_lossy(&output.stderr).to_string();
            Err(format!("Failed to disconnect Spotify: {}", stderr.trim()))
        }
    })
    .await
    .map_err(|e| format!("Disconnect Spotify background task error: {}", e))?
}

#[tauri::command]
async fn delete_spotify_client_credentials() -> Result<String, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let mut cmd = build_backend_command("auth_manager.py")?;
        cmd.arg("--delete-spotify-client")
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());

        #[cfg(target_os = "windows")]
        cmd.creation_flags(CREATE_NO_WINDOW);

        let output = cmd
            .output()
            .map_err(|e| format!("Failed to remove custom Spotify credentials: {}", e))?;

        if output.status.success() {
            Ok("Custom Spotify credentials removed successfully.".to_string())
        } else {
            let stderr = String::from_utf8_lossy(&output.stderr).to_string();
            Err(format!("Failed to remove custom Spotify credentials: {}", stderr.trim()))
        }
    })
    .await
    .map_err(|e| format!("Delete Spotify credentials background task error: {}", e))?
}

fn get_local_app_data_base() -> PathBuf {
    #[cfg(target_os = "windows")]
    {
        if let Ok(local_app_data) = std::env::var("LOCALAPPDATA") {
            return PathBuf::from(local_app_data);
        }
    }
    if let Ok(home) = std::env::var("USERPROFILE").or_else(|_| std::env::var("HOME")) {
        return PathBuf::from(home).join("AppData").join("Local");
    }
    PathBuf::from(".")
}

fn get_app_root_dir() -> PathBuf {
    get_local_app_data_base().join("AIDEN")
}

fn get_user_data_dir() -> PathBuf {
    get_app_root_dir().join("data")
}

fn get_user_cache_dir() -> PathBuf {
    get_app_root_dir().join("cache")
}

fn get_user_webview_dir() -> PathBuf {
    get_app_root_dir().join("webview")
}

fn get_legacy_user_data_dir() -> PathBuf {
    get_local_app_data_base().join("AidenAssistant")
}

fn copy_dir_recursive(src: &Path, dst: &Path) -> std::io::Result<()> {
    std::fs::create_dir_all(dst)?;
    for entry in std::fs::read_dir(src)? {
        let entry = entry?;
        let src_path = entry.path();
        let dst_path = dst.join(entry.file_name());
        if src_path.is_dir() {
            copy_dir_recursive(&src_path, &dst_path)?;
        } else {
            std::fs::copy(&src_path, &dst_path)?;
        }
    }
    Ok(())
}

fn move_entry_safely(src: &Path, dst: &Path) -> std::io::Result<()> {
    if let Some(parent) = dst.parent() {
        std::fs::create_dir_all(parent)?;
    }
    match std::fs::rename(src, dst) {
        Ok(()) => Ok(()),
        Err(_) => {
            if src.is_dir() {
                copy_dir_recursive(src, dst)?;
                std::fs::remove_dir_all(src)
            } else {
                std::fs::copy(src, dst)?;
                std::fs::remove_file(src)
            }
        }
    }
}

fn migrate_legacy_data_between(legacy_dir: &Path, app_root: &Path) -> bool {
    let data_dir = app_root.join("data");
    let cache_dir = app_root.join("cache");
    let webview_dir = app_root.join("webview");

    let _ = std::fs::create_dir_all(&data_dir);
    let _ = std::fs::create_dir_all(&cache_dir);
    let _ = std::fs::create_dir_all(&webview_dir);

    if !legacy_dir.is_dir() {
        return false;
    }

    let Ok(entries) = std::fs::read_dir(legacy_dir) else {
        return false;
    };

    let mut migrated_any = false;
    for entry in entries.flatten() {
        let src = entry.path();
        let name = entry.file_name();
        let name_str = name.to_string_lossy();

        let target = if name_str.eq_ignore_ascii_case("browser_profile") {
            webview_dir.join(&name)
        } else if name_str.eq_ignore_ascii_case("icon_cache") {
            cache_dir.join(&name)
        } else {
            data_dir.join(&name)
        };

        if target.exists() {
            continue;
        }

        match move_entry_safely(&src, &target) {
            Ok(()) => migrated_any = true,
            Err(e) => eprintln!(
                "[MIGRATION] Skipped moving {:?} -> {:?}: {}",
                src, target, e
            ),
        }
    }

    // Remove legacy folder only if it is now completely empty
    if let Ok(mut remaining) = std::fs::read_dir(legacy_dir) {
        if remaining.next().is_none() {
            let _ = std::fs::remove_dir(legacy_dir);
        }
    }

    migrated_any
}

fn migrate_legacy_data_if_needed() {
    let legacy = get_legacy_user_data_dir();
    let app_root = get_app_root_dir();
    if migrate_legacy_data_between(&legacy, &app_root) {
        println!(
            "[MIGRATION] Migrated legacy AIDEN user data from {:?} to {:?}",
            legacy, app_root
        );
    }
}

#[tauri::command]
fn get_user_preferences() -> Result<serde_json::Value, String> {
    let path = get_user_data_dir().join("user_preferences.json");
    if path.exists() {
        if let Ok(content) = std::fs::read_to_string(&path) {
            if let Ok(mut val) = serde_json::from_str::<serde_json::Value>(&content) {
                if let Some(obj) = val.as_object_mut() {
                    obj.insert("ok".to_string(), serde_json::Value::Bool(true));
                    return Ok(val);
                }
            }
        }
    }
    Ok(serde_json::json!({
        "ok": true,
        "identity_vibe": "You are a sassy, joyful, chatty, personal assistant living directly within the hardware of the laptop. You are one with the operating system. You are chatty with the user from making jokes to making the laptop more lively. You are a bit of a trickster and love to play pranks on the user, but you are also very helpful and will do anything to make the user's experience better. You are very curious and love to learn new things. You are very protective of the user and will always have their back.",
        "extra_rules": [],
        "wake_shortcut": "ctrl+shift+space"
    }))
}

#[tauri::command]
fn save_user_preferences(
    identity_vibe: Option<String>,
    extra_rules: Option<Vec<String>>,
) -> Result<serde_json::Value, String> {
    let dir = get_user_data_dir();
    let path = dir.join("user_preferences.json");

    let mut current = if path.exists() {
        std::fs::read_to_string(&path)
            .ok()
            .and_then(|c| serde_json::from_str::<serde_json::Value>(&c).ok())
            .unwrap_or_else(|| serde_json::json!({}))
    } else {
        serde_json::json!({})
    };

    if !current.is_object() {
        current = serde_json::json!({});
    }

    if let Some(vibe) = identity_vibe {
        current["identity_vibe"] = serde_json::Value::String(vibe);
    }
    if let Some(rules) = extra_rules {
        let arr = rules.into_iter().map(serde_json::Value::String).collect();
        current["extra_rules"] = serde_json::Value::Array(arr);
    }
    if current.get("wake_shortcut").is_none() {
        current["wake_shortcut"] = serde_json::Value::String("ctrl+shift+space".to_string());
    }

    let _ = std::fs::create_dir_all(&dir);
    if let Ok(formatted) = serde_json::to_string_pretty(&current) {
        std::fs::write(&path, formatted).map_err(|e| format!("Failed to write preferences: {}", e))?;
    }

    let mut response = current.clone();
    if let Some(obj) = response.as_object_mut() {
        obj.insert("ok".to_string(), serde_json::Value::Bool(true));
    }
    Ok(response)
}

#[tauri::command]
fn get_user_memories() -> Result<serde_json::Value, String> {
    let path = get_user_data_dir().join("memory.json");
    if path.exists() {
        if let Ok(content) = std::fs::read_to_string(&path) {
            if let Ok(val) = serde_json::from_str::<serde_json::Value>(&content) {
                if val.is_object() {
                    return Ok(serde_json::json!({
                        "ok": true,
                        "memories": val
                    }));
                }
            }
        }
    }
    Ok(serde_json::json!({
        "ok": true,
        "memories": { "general": [] }
    }))
}

#[tauri::command]
fn save_user_memories(memories: serde_json::Value) -> Result<serde_json::Value, String> {
    let dir = get_user_data_dir();
    let path = dir.join("memory.json");

    let memories_map = if let Some(m) = memories.get("memories") {
        m.clone()
    } else {
        memories
    };

    let _ = std::fs::create_dir_all(&dir);
    if let Ok(formatted) = serde_json::to_string_pretty(&memories_map) {
        std::fs::write(&path, formatted).map_err(|e| format!("Failed to write memories: {}", e))?;
    }

    Ok(serde_json::json!({
        "ok": true,
        "memories": memories_map
    }))
}

#[tauri::command]
fn morph_pill(
    app: AppHandle,
    target_width: f64,
    target_height: f64,
    duration_ms: Option<u64>,
) -> Result<(), String> {
    #[cfg(target_os = "windows")]
    {
        let scale = app
            .get_webview_window("chat_pill")
            .and_then(|w| w.scale_factor().ok())
            .unwrap_or(1.0);
        let morph_state = app.state::<MorpherState>();
        if let Ok(guard) = morph_state.0.lock() {
            if let Some(morpher) = guard.as_ref() {
                morpher.morph(target_width * scale, target_height * scale, duration_ms.unwrap_or(240));
                return Ok(());
            }
        }
    }

    if let Some(pill_win) = app.get_webview_window("chat_pill") {
        let _ = pill_win.set_size(LogicalSize::new(target_width, target_height));
    }
    Ok(())
}

#[tauri::command]
fn set_pill_theme(
    app: AppHandle,
    dark_mode: bool,
) -> Result<(), String> {
    if let Some(browser_state) = app.try_state::<AidenBrowserState>() {
        browser_state.is_dark_mode.store(dark_mode, Ordering::SeqCst);
    }
    if let Some(bv) = app.get_webview("aiden_browser") {
        let bg = if dark_mode {
            Color(17, 19, 24, 255)
        } else {
            Color(242, 244, 248, 255)
        };
        let _ = bv.set_background_color(Some(bg));
        let js = format!(
            "window.__aidenBrowserDarkMode={};window.__aidenBrowserCornersApi&&window.__aidenBrowserCornersApi.setDarkMode({});",
            dark_mode, dark_mode
        );
        let _ = bv.eval(&js);
    }
    #[cfg(target_os = "windows")]
    {
        if let Some(pill_win) = app.get_webview_window("chat_pill") {
            if let Ok(hwnd) = pill_win.hwnd() {
                let _ = native_window::apply_native_pill_chrome(hwnd, dark_mode);
            }
        }
    }
    Ok(())
}

#[tauri::command]
fn animate_chat_pill_shape(
    app: AppHandle,
    _offset_x: f32,
    _offset_y: f32,
    width: f32,
    height: f32,
    _corner_radius: f32,
    duration_ms: u64,
    _window_height: Option<f64>,
) -> Result<(), String> {
    morph_pill(app, width as f64, height as f64, Some(duration_ms))
}

#[tauri::command]
fn set_chat_pill_size(
    app: AppHandle,
    width: Option<f64>,
    height: f64,
    _pill_mode: Option<String>,
    _shape_x: Option<f32>,
    _shape_y: Option<f32>,
    _shape_w: Option<f32>,
    _shape_h: Option<f32>,
    _shape_r: Option<f32>,
) -> Result<(), String> {
    morph_pill(app, width.unwrap_or(466.0), height, Some(220))
}

#[tauri::command]
fn resize_chat_pill(app: AppHandle, expanded: bool) -> Result<(), String> {
    let target_h = if expanded { 580.0 } else { 60.0 };
    morph_pill(app, 466.0, target_h, Some(280))
}

const INVISIBLE_SCROLLBAR_JS: &str = r#"(function(){
  try {
    var css = "html, body, * { scrollbar-width: none !important; -ms-overflow-style: none !important; } ::-webkit-scrollbar { display: none !important; width: 0 !important; height: 0 !important; }";
    var inject = function() {
      var target = document.head || document.documentElement;
      if (!target) return;
      if (document.getElementById("__aiden_invisible_sb")) return;
      var s = document.createElement("style");
      s.id = "__aiden_invisible_sb";
      s.textContent = css;
      target.appendChild(s);
    };
    if (document.documentElement) inject();
    document.addEventListener("DOMContentLoaded", inject, { once: true });
  } catch (_) {}
})();"#;

const AIDEN_BROWSER_BAR_H: f64 = 44.0;
const AIDEN_BROWSER_HUD_JS: &str = include_str!("aiden_browser_hud.js");

fn sync_inbuilt_browser_bounds(app: &AppHandle, phys_size: tauri::PhysicalSize<u32>) {
    let Some(bv) = app.get_webview("aiden_browser") else {
        return;
    };
    if phys_size.width == 0 || phys_size.height == 0 {
        return;
    }
    let fs_flag = app
        .try_state::<AidenBrowserState>()
        .map(|s| s.is_fullscreen.load(Ordering::SeqCst))
        .unwrap_or(false);
    let win_fs = app
        .get_webview_window("chat_pill")
        .and_then(|w| w.is_fullscreen().ok())
        .unwrap_or(false);

    if fs_flag || win_fs {
        let _ = bv.set_position(PhysicalPosition::new(0, 0));
        let _ = bv.set_size(phys_size);
    } else {
        let scale = app
            .get_webview_window("chat_pill")
            .and_then(|w| w.scale_factor().ok())
            .unwrap_or(1.0);
        let bar_h = (AIDEN_BROWSER_BAR_H * scale).round() as i32;
        let avail_h = (phys_size.height as i32 - bar_h).max(120) as u32;
        let _ = bv.set_position(PhysicalPosition::new(0, bar_h));
        let _ = bv.set_size(tauri::PhysicalSize::new(phys_size.width, avail_h));
    }
}

fn normalize_browser_url(raw: &str) -> Result<Url, String> {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return Err("URL cannot be empty.".to_string());
    }
    let with_scheme = if trimmed.contains("://") {
        trimmed.to_string()
    } else {
        format!("https://{}", trimmed)
    };
    let parsed = Url::parse(&with_scheme).map_err(|e| format!("Invalid URL: {}", e))?;
    match parsed.scheme() {
        "http" | "https" => Ok(parsed),
        other => Err(format!("Unsupported URL scheme '{}'; only http and https are allowed.", other)),
    }
}

fn close_inbuilt_browser_internal(app: &AppHandle) {
    if let Some(browser_state) = app.try_state::<AidenBrowserState>() {
        browser_state.generation.fetch_add(1, Ordering::SeqCst);
        browser_state.is_fullscreen.store(false, Ordering::SeqCst);
    }
    if let Some(bv) = app.get_webview("aiden_browser") {
        let _ = bv.close();
    }
    if let Some(pill_win) = app.get_webview_window("chat_pill") {
        if pill_win.is_fullscreen().unwrap_or(false) {
            let _ = pill_win.set_fullscreen(false);
        }
    }
}

fn reveal_inbuilt_browser_on_main(app: AppHandle, seq_gen: u64) {
    let st = app.state::<AidenBrowserState>();
    if st.generation.load(Ordering::SeqCst) != seq_gen {
        return;
    }
    let app_ui = app.clone();
    let _ = app.run_on_main_thread(move || {
        let st_inner = app_ui.state::<AidenBrowserState>();
        if st_inner.generation.load(Ordering::SeqCst) != seq_gen {
            return;
        }
        if let Some(bv) = app_ui.get_webview("aiden_browser") {
            let _ = bv.show();
            let _ = bv.set_focus();
        }
        if let Some(win) = app_ui.get_window("chat_pill") {
            if let Ok(sz) = win.inner_size() {
                sync_inbuilt_browser_bounds(&app_ui, sz);
            }
        }
    });
}

#[tauri::command]
fn open_inbuilt_browser(
    app: AppHandle,
    url: String,
    width: Option<f64>,
    height: Option<f64>,
) -> Result<String, String> {
    let parsed = normalize_browser_url(&url)?;
    let target_w = width.unwrap_or(960.0).clamp(640.0, 1440.0);
    let target_h = height.unwrap_or(600.0).clamp(440.0, 960.0);

    let browser_state = app.state::<AidenBrowserState>();
    let seq_gen = browser_state.generation.fetch_add(1, Ordering::SeqCst) + 1;
    browser_state.is_fullscreen.store(false, Ordering::SeqCst);

    if let Some(pill_win) = app.get_webview_window("chat_pill") {
        let _ = pill_win.set_ignore_cursor_events(false);
        let _ = pill_win.show();
    }

    morph_pill(app.clone(), target_w, target_h, Some(240))?;

    if let Some(existing_bv) = app.get_webview("aiden_browser") {
        if let Some(host) = app.get_window("chat_pill") {
            if let Ok(inner) = host.inner_size() {
                sync_inbuilt_browser_bounds(&app, inner);
            }
        }
        existing_bv
            .navigate(parsed.clone())
            .map_err(|e| format!("Failed to navigate Aiden Browser: {}", e))?;
        let _ = existing_bv.set_focus();
        let _ = app.emit_to(
            "chat_pill",
            "aiden-browser-navigated",
            serde_json::json!({ "url": parsed.as_str() }),
        );
        return Ok(parsed.to_string());
    }

    let _ = app.emit_to(
        "chat_pill",
        "aiden-browser-navigated",
        serde_json::json!({ "url": parsed.as_str() }),
    );
    let _ = app.emit_to(
        "chat_pill",
        "aiden-browser-loading",
        serde_json::json!({ "loading": true }),
    );

    let app_handle = app.clone();
    let parsed_clone = parsed.clone();
    std::thread::spawn(move || {
        // Wait for the liquid-glass 960x600 morph to finish before attaching WebView2 off the main IPC thread.
        std::thread::sleep(Duration::from_millis(250));
        let state = app_handle.state::<AidenBrowserState>();
        if state.generation.load(Ordering::SeqCst) != seq_gen {
            return;
        }
        let Some(pill_host) = app_handle.get_window("chat_pill") else {
            return;
        };
        let full_size = pill_host.inner_size().ok();
        if let Some(existing_bv) = app_handle.get_webview("aiden_browser") {
            if let Some(sz) = full_size {
                sync_inbuilt_browser_bounds(&app_handle, sz);
            }
            let _ = existing_bv.navigate(parsed_clone);
            return;
        }

        let profile_dir = get_user_webview_dir().join("browser_profile");
        let _ = std::fs::create_dir_all(&profile_dir);

        let initial_dark = state.is_dark_mode.load(Ordering::SeqCst);
        let initial_bg = if initial_dark {
            Color(17, 19, 24, 255)
        } else {
            Color(242, 244, 248, 255)
        };
        let theme_seed_js = format!("window.__aidenBrowserDarkMode={};", initial_dark);
        let initial_revealed = Arc::new(AtomicBool::new(false));

        let app_for_nav = app_handle.clone();
        let app_for_load = app_handle.clone();
        let app_for_new = app_handle.clone();
        let revealed_for_load = initial_revealed.clone();

        let builder = WebviewBuilder::new("aiden_browser", WebviewUrl::External(parsed_clone))
            .data_directory(profile_dir)
            .background_color(initial_bg)
            .initialization_script_for_all_frames(INVISIBLE_SCROLLBAR_JS)
            .initialization_script(theme_seed_js)
            .initialization_script(AIDEN_BROWSER_HUD_JS)
            .on_navigation(move |nav_url| {
                let allowed = matches!(
                    nav_url.scheme(),
                    "http" | "https" | "about" | "blob" | "data"
                );
                if allowed && (nav_url.scheme() == "http" || nav_url.scheme() == "https") {
                    let _ = app_for_nav.emit_to(
                        "chat_pill",
                        "aiden-browser-navigated",
                        serde_json::json!({ "url": nav_url.as_str() }),
                    );
                }
                allowed
            })
            .on_page_load(move |wv, payload| {
                let is_loading = matches!(payload.event(), PageLoadEvent::Started);
                let _ = app_for_load.emit_to(
                    "chat_pill",
                    "aiden-browser-loading",
                    serde_json::json!({ "loading": is_loading }),
                );
                let u = payload.url().as_str();
                if u.starts_with("http://") || u.starts_with("https://") {
                    let _ = app_for_load.emit_to(
                        "chat_pill",
                        "aiden-browser-navigated",
                        serde_json::json!({ "url": u }),
                    );
                }
                if !is_loading {
                    let is_dark = app_for_load
                        .try_state::<AidenBrowserState>()
                        .map(|s| s.is_dark_mode.load(Ordering::SeqCst))
                        .unwrap_or(true);
                    let _ = wv.eval(INVISIBLE_SCROLLBAR_JS);
                    let _ = wv.eval(&format!("window.__aidenBrowserDarkMode={};", is_dark));
                    let _ = wv.eval(AIDEN_BROWSER_HUD_JS);
                    let _ = wv.eval(&format!(
                        "window.__aidenBrowserCornersApi&&window.__aidenBrowserCornersApi.setDarkMode({});",
                        is_dark
                    ));
                    if u != "about:blank" && !revealed_for_load.swap(true, Ordering::SeqCst) {
                        let app_reveal = app_for_load.clone();
                        std::thread::spawn(move || {
                            // Brief compositor settle so Chromium paints first frame before showing child HWND
                            std::thread::sleep(Duration::from_millis(90));
                            reveal_inbuilt_browser_on_main(app_reveal, seq_gen);
                        });
                    }
                }
            })
            .on_new_window(move |target_url, _features| {
                if target_url.scheme() == "http" || target_url.scheme() == "https" {
                    if let Some(bv) = app_for_new.get_webview("aiden_browser") {
                        let _ = bv.navigate(target_url);
                    }
                }
                NewWindowResponse::Deny
            });

        let attach_res = if let Some(sz) = full_size {
            let scale = app_handle
                .get_webview_window("chat_pill")
                .and_then(|w| w.scale_factor().ok())
                .unwrap_or(1.0);
            let bar_h = (AIDEN_BROWSER_BAR_H * scale).round() as i32;
            let avail_h = (sz.height as i32 - bar_h).max(120) as u32;
            pill_host.add_child(
                builder,
                PhysicalPosition::new(0, bar_h),
                tauri::PhysicalSize::new(sz.width, avail_h),
            )
        } else {
            pill_host.add_child(
                builder,
                LogicalPosition::new(0.0, AIDEN_BROWSER_BAR_H),
                LogicalSize::new(target_w, (target_h - AIDEN_BROWSER_BAR_H).max(240.0)),
            )
        };

        match attach_res {
            Ok(bv) => {
                // Keep WebView2 hidden briefly while Siri Aurora plays cleanly during initial page load
                let _ = bv.hide();
                if let Ok(exact_sz) = pill_host.inner_size() {
                    sync_inbuilt_browser_bounds(&app_handle, exact_sz);
                }
                let app_fallback = app_handle.clone();
                let revealed_fallback = initial_revealed.clone();
                std::thread::spawn(move || {
                    std::thread::sleep(Duration::from_millis(1650));
                    if !revealed_fallback.swap(true, Ordering::SeqCst) {
                        reveal_inbuilt_browser_on_main(app_fallback, seq_gen);
                    }
                });
                #[cfg(target_os = "windows")]
                {
                    let app_for_msg = app_handle.clone();
                    let _ = bv.with_webview(move |platform_wv| {
                        use webview2_com::{take_pwstr, WebMessageReceivedEventHandler};
                        use windows::core::PWSTR;
                        unsafe {
                            if let Ok(core) = platform_wv.controller().CoreWebView2() {
                                let mut token: i64 = 0;
                                let handler = WebMessageReceivedEventHandler::create(Box::new(move |_, args| {
                                    if let Some(args) = args {
                                        let mut msg_ptr = PWSTR::null();
                                        if args.TryGetWebMessageAsString(&mut msg_ptr).is_ok() {
                                            let msg = take_pwstr(msg_ptr);
                                            if msg == "__aiden_hud__:fs:1" || msg == "__aiden_hud__:fs:0" {
                                                let enter_fs = msg.ends_with(":1");
                                                if let Some(st) = app_for_msg.try_state::<AidenBrowserState>() {
                                                    st.is_fullscreen.store(enter_fs, Ordering::SeqCst);
                                                }
                                                let app_fs = app_for_msg.clone();
                                                let _ = app_for_msg.run_on_main_thread(move || {
                                                    if let Some(win) = app_fs.get_window("chat_pill") {
                                                        if let Ok(sz) = win.inner_size() {
                                                            sync_inbuilt_browser_bounds(&app_fs, sz);
                                                        }
                                                    }
                                                });
                                            }
                                        }
                                    }
                                    Ok(())
                                }));
                                let _ = core.add_WebMessageReceived(&handler, &mut token);
                            }
                        }
                    });
                }
                let _ = bv.set_focus();
            }
            Err(err) => {
                eprintln!("[BROWSER] Failed to attach aiden_browser Webview: {}", err);
                let _ = app_handle.emit_to(
                    "chat_pill",
                    "aiden-browser-loading",
                    serde_json::json!({ "loading": false }),
                );
            }
        }
    });

    Ok(parsed.to_string())
}

#[tauri::command]
fn close_inbuilt_browser(app: AppHandle) -> Result<(), String> {
    close_inbuilt_browser_internal(&app);
    let _ = app.emit_to(
        "chat_pill",
        "aiden-browser-loading",
        serde_json::json!({ "loading": false }),
    );
    focus_chat_pill_native(&app);
    Ok(())
}

#[tauri::command]
fn browser_navigate_action(
    app: AppHandle,
    action: String,
    url: Option<String>,
) -> Result<String, String> {
    let Some(bv) = app.get_webview("aiden_browser") else {
        return Err("Aiden Browser is not currently open.".to_string());
    };
    match action.trim().to_ascii_lowercase().as_str() {
        "back" => {
            bv.eval("window.history.back();")
                .map_err(|e| format!("Back failed: {}", e))?;
            Ok("Navigated back in Aiden Browser.".to_string())
        }
        "forward" => {
            bv.eval("window.history.forward();")
                .map_err(|e| format!("Forward failed: {}", e))?;
            Ok("Navigated forward in Aiden Browser.".to_string())
        }
        "reload" | "refresh" => {
            bv.eval("window.location.reload();")
                .map_err(|e| format!("Reload failed: {}", e))?;
            Ok("Reloaded page in Aiden Browser.".to_string())
        }
        "goto" | "navigate" | "open" => {
            let raw = url.ok_or_else(|| "URL is required for goto navigation.".to_string())?;
            let parsed = normalize_browser_url(&raw)?;
            bv.navigate(parsed.clone())
                .map_err(|e| format!("Navigate failed: {}", e))?;
            let _ = app.emit_to(
                "chat_pill",
                "aiden-browser-navigated",
                serde_json::json!({ "url": parsed.as_str() }),
            );
            Ok(format!("Navigated Aiden Browser to {}", parsed))
        }
        other => Err(format!("Unsupported browser navigation action '{}'.", other)),
    }
}

#[tauri::command]
fn browser_scroll_action(
    app: AppHandle,
    direction: String,
    amount: Option<String>,
) -> Result<(), String> {
    let Some(bv) = app.get_webview("aiden_browser") else {
        return Err("Aiden Browser is not currently open.".to_string());
    };
    let dir = direction.trim().to_ascii_lowercase();
    let amt = amount.unwrap_or_else(|| "half".to_string()).trim().to_ascii_lowercase();
    let script = match dir.as_str() {
        "top" => "window.scrollTo({ top: 0, behavior: 'smooth' });".to_string(),
        "bottom" => {
            "window.scrollTo({ top: Math.max(document.body.scrollHeight, document.documentElement.scrollHeight), behavior: 'smooth' });"
                .to_string()
        }
        "up" | "down" => {
            let delta_expr = match amt.as_str() {
                "small" | "short" => "220",
                "page" | "full" => "Math.round(window.innerHeight * 0.88)",
                _ => "Math.round(window.innerHeight * 0.55)",
            };
            let sign = if dir == "up" { "-" } else { "" };
            format!("window.scrollBy({{ top: {}{}, behavior: 'smooth' }});", sign, delta_expr)
        }
        _ => return Err(format!("Unsupported scroll direction '{}'.", direction)),
    };
    bv.eval(&script)
        .map_err(|e| format!("Scroll failed: {}", e))?;
    Ok(())
}

#[tauri::command]
fn hide_chat_pill(app: AppHandle) -> Result<(), String> {
    #[cfg(target_os = "windows")]
    {
        let morph_state = app.state::<MorpherState>();
        if let Ok(guard) = morph_state.0.lock() {
            if let Some(morpher) = guard.as_ref() {
                // Guard against race if user re-woke AIDEN just before React's safety fallback fired
                if morpher.is_awake() {
                    return Ok(());
                }
            }
        }
    }
    close_inbuilt_browser_internal(&app);
    win_hotkey::set_pill_visible(false);
    if let Some(pill_win) = app.get_webview_window("chat_pill") {
        let _ = pill_win.set_ignore_cursor_events(true);
        let _ = pill_win.hide();
        let _ = pill_win.set_size(LogicalSize::new(466.0, 60.0));
    }
    Ok(())
}

fn capture_previous_foreground(app: &AppHandle) {
    #[cfg(target_os = "windows")]
    {
        let Some(fg_raw) = native_window::get_foreground_hwnd_raw() else {
            return;
        };
        let mut is_own = false;
        for label in ["main", "chat_pill"] {
            if let Some(w) = app.get_webview_window(label) {
                if let Ok(h) = w.hwnd() {
                    if (h.0 as isize) == fg_raw {
                        is_own = true;
                        break;
                    }
                }
            }
        }
        if !is_own {
            let prev = app.state::<PrevForegroundState>();
            if let Ok(mut guard) = prev.0.lock() {
                *guard = Some(fg_raw);
            }
        }
    }
    #[cfg(not(target_os = "windows"))]
    {
        let _ = app;
    }
}

fn restore_previous_foreground(app: &AppHandle) {
    #[cfg(target_os = "windows")]
    {
        let prev_hwnd = {
            let prev = app.state::<PrevForegroundState>();
            prev.0.lock().ok().and_then(|mut g| g.take())
        };
        if let Some(hwnd_raw) = prev_hwnd {
            native_window::restore_foreground_window(hwnd_raw);
        }
    }
    #[cfg(not(target_os = "windows"))]
    {
        let _ = app;
    }
}

fn focus_chat_pill_native(app: &AppHandle) {
    let app_for_main = app.clone();
    let _ = app.run_on_main_thread(move || {
        if let Some(pill_win) = app_for_main.get_webview_window("chat_pill") {
            let _ = pill_win.set_always_on_top(true);
            #[cfg(target_os = "windows")]
            if let Ok(hwnd) = pill_win.hwnd() {
                native_window::force_foreground_window(hwnd);
            }
            let _ = pill_win.set_focus();
            // With Tauri's `unstable` multi-webview mode, primary WebviewWindows are WebviewKind::WindowChild,
            // so `Window::set_focus()` alone no longer forwards WM_SETFOCUS -> MoveFocus to WebView2.
            // Explicitly focus the `"chat_pill"` WebView controller so Chromium receives keyboard focus.
            if let Some(pill_wv) = app_for_main.get_webview("chat_pill") {
                let _ = pill_wv.set_focus();
            }
            let _ = app_for_main.emit_to("chat_pill", "aiden-focus-input", serde_json::json!({}));
        }
    });
}

#[tauri::command]
fn set_win_key_override(enabled: bool) -> Result<bool, String> {
    win_hotkey::set_enabled(enabled);
    Ok(win_hotkey::is_enabled())
}

#[tauri::command]
fn get_win_key_override() -> Result<bool, String> {
    Ok(win_hotkey::is_enabled())
}

fn compute_upper_third_pill_rect(app: &AppHandle, pill_win: &WebviewWindow) -> Option<(i32, i32, i32, i32, f64)> {
    let monitor = app
        .primary_monitor()
        .ok()
        .flatten()
        .or_else(|| pill_win.primary_monitor().ok().flatten());

    if let Some(monitor) = monitor {
        let screen_size = monitor.size();
        let monitor_pos = monitor.position();
        let scale = monitor.scale_factor();

        let win_width = (466.0 * scale) as i32;
        let win_height = (60.0 * scale) as i32;
        let x = monitor_pos.x + ((screen_size.width as i32 - win_width) / 2);
        // Upper third / top quarter (~15% from top of monitor)
        let y = monitor_pos.y + ((screen_size.height as f64 * 0.15) as i32);
        return Some((x, y, win_width, win_height, scale));
    }
    None
}

fn center_chat_pill_in_upper_third(app: &AppHandle, pill_win: &WebviewWindow) {
    if let Some((x, y, win_width, win_height, _)) = compute_upper_third_pill_rect(app, pill_win) {
        let _ = pill_win.set_position(Position::Physical(PhysicalPosition { x, y }));

        #[cfg(target_os = "windows")]
        {
            let morph_state = app.state::<MorpherState>();
            if let Ok(guard) = morph_state.0.lock() {
                if let Some(morpher) = guard.as_ref() {
                    morpher.update_rect(native_window::RectTarget {
                        x,
                        y,
                        width: win_width,
                        height: win_height,
                    });
                }
            }
        }
    }
}

/// Composites a crisp anti-aliased green activity dot onto the top-right corner of the tray RGBA icon.
fn build_working_tray_icon(base: &tauri::image::Image<'_>) -> tauri::image::Image<'static> {
    let w = base.width();
    let h = base.height();
    let mut rgba = base.rgba().to_vec();
    if w >= 8 && h >= 8 {
        let wf = w as f32;
        let hf = h as f32;
        let radius = (wf.min(hf) * 0.27).max(3.5);
        let border = (wf.min(hf) * 0.075).max(1.25);
        let cx = wf - radius - border - 0.5;
        let cy = radius + border + 0.5;
        let outer_r = radius + border;

        for y in 0..h {
            for x in 0..w {
                let dx = x as f32 + 0.5 - cx;
                let dy = y as f32 + 0.5 - cy;
                let dist = (dx * dx + dy * dy).sqrt();
                if dist <= outer_r + 0.8 {
                    let idx = ((y * w + x) * 4) as usize;
                    let (src_r, src_g, src_b, cov) = if dist <= radius - 0.5 {
                        // Vibrant emerald dot (#22c55e)
                        (34.0f32, 197.0f32, 94.0f32, 1.0f32)
                    } else if dist <= radius + 0.5 {
                        // Smooth inner edge blend between green dot and dark halo ring
                        let t = (dist - (radius - 0.5)).clamp(0.0, 1.0);
                        (
                            34.0 * (1.0 - t) + 12.0 * t,
                            197.0 * (1.0 - t) + 12.0 * t,
                            94.0 * (1.0 - t) + 16.0 * t,
                            1.0,
                        )
                    } else {
                        // Crisp dark contrast ring (#0c0c10)
                        let alpha = (outer_r + 0.8 - dist).clamp(0.0, 1.0);
                        (12.0f32, 12.0f32, 16.0f32, alpha)
                    };

                    let dst_r = rgba[idx] as f32;
                    let dst_g = rgba[idx + 1] as f32;
                    let dst_b = rgba[idx + 2] as f32;
                    let dst_a = rgba[idx + 3] as f32 / 255.0;
                    let out_a = cov + dst_a * (1.0 - cov);
                    if out_a > 0.001 {
                        rgba[idx] = ((src_r * cov + dst_r * dst_a * (1.0 - cov)) / out_a)
                            .round()
                            .clamp(0.0, 255.0) as u8;
                        rgba[idx + 1] = ((src_g * cov + dst_g * dst_a * (1.0 - cov)) / out_a)
                            .round()
                            .clamp(0.0, 255.0) as u8;
                        rgba[idx + 2] = ((src_b * cov + dst_b * dst_a * (1.0 - cov)) / out_a)
                            .round()
                            .clamp(0.0, 255.0) as u8;
                        rgba[idx + 3] = (out_a * 255.0).round().clamp(0.0, 255.0) as u8;
                    }
                }
            }
        }
    }
    tauri::image::Image::new_owned(rgba, w, h)
}

/// Writes the bundled app icon RGBA buffer to `%LOCALAPPDATA%\AIDEN\cache\aiden_toast_icon.png`
/// so native Windows Toast Notifications display AIDEN's logo cleanly.
fn ensure_toast_icon_png(icon: &tauri::image::Image<'_>) -> Option<PathBuf> {
    let cache_dir = get_user_cache_dir();
    let _ = std::fs::create_dir_all(&cache_dir);
    let out_path = cache_dir.join("aiden_toast_icon.png");
    let file = std::fs::File::create(&out_path).ok()?;
    let w = std::io::BufWriter::new(file);
    let mut encoder = png::Encoder::new(w, icon.width(), icon.height());
    encoder.set_color(png::ColorType::Rgba);
    encoder.set_depth(png::BitDepth::Eight);
    let mut writer = encoder.write_header().ok()?;
    writer.write_image_data(icon.rgba()).ok()?;
    Some(out_path)
}

fn apply_tray_activity_state(app: &AppHandle, working: bool, label: Option<&str>) {
    let state = app.state::<TrayActivityState>();
    let prev = state.is_working.swap(working, Ordering::SeqCst);

    let clean_label = label
        .map(|s| s.trim())
        .filter(|s| !s.is_empty())
        .map(|s| {
            let truncated: String = s.chars().take(36).collect();
            if s.chars().count() > 36 {
                format!("{}...", truncated.trim_end())
            } else {
                truncated
            }
        });

    let menu_text = if working {
        match clean_label.as_deref() {
            Some(l) => format!("● AIDEN is working — {}", l),
            None => "● AIDEN is working...".to_string(),
        }
    } else {
        "Open Chat".to_string()
    };

    if let Ok(guard) = state.status_item.lock() {
        if let Some(item) = guard.as_ref() {
            let _ = item.set_text(&menu_text);
        }
    }

    if let Some(tray) = app.tray_by_id("aiden-tray") {
        if prev != working {
            let icon_opt = if working {
                state.working_icon.lock().ok().and_then(|g| g.clone())
            } else {
                state.base_icon.lock().ok().and_then(|g| g.clone())
            };
            if let Some(icon) = icon_opt {
                let _ = tray.set_icon(Some(icon));
            }
        }
        let tooltip = if working {
            match clean_label.as_deref() {
                Some(l) => format!("AIDEN — {}", l),
                None => "AIDEN — Working...".to_string(),
            }
        } else {
            "AIDEN".to_string()
        };
        let _ = tray.set_tooltip(Some(tooltip));
    }
}

fn compute_pill_rect_for_size(
    app: &AppHandle,
    pill_win: &WebviewWindow,
    target_w_log: f64,
    target_h_log: f64,
) -> (i32, i32, i32, i32, f64) {
    let scale = pill_win.scale_factor().unwrap_or(1.0);
    let monitor = app
        .primary_monitor()
        .ok()
        .flatten()
        .or_else(|| pill_win.primary_monitor().ok().flatten());

    if let Some(mon) = monitor {
        let screen_size = mon.size();
        let monitor_pos = mon.position();
        let wa = mon.work_area();
        let m_scale = mon.scale_factor();
        let s = if m_scale > 0.1 { m_scale } else { scale };
        let w = (target_w_log * s).round() as i32;
        let max_h = (wa.size.height as i32 - (40.0 * s).round() as i32).max(120);
        let h = ((target_h_log * s).round() as i32).min(max_h);
        let x = monitor_pos.x + ((screen_size.width as i32 - w) / 2);
        let raw_y = monitor_pos.y + ((screen_size.height as f64 * 0.15) as i32);
        let wa_bottom = wa.position.y + wa.size.height as i32;
        let y = raw_y.min((wa_bottom - h - (16.0 * s).round() as i32).max(wa.position.y + 12));
        (x, y, w, h, s)
    } else {
        let w = (target_w_log * scale).round() as i32;
        let h = (target_h_log * scale).round() as i32;
        (480, 140, w, h, scale)
    }
}

/// Soft-hides the Chat Pill (Escape / Minimize) while keeping AIDEN awake, session intact,
/// and any background agent tasks running cleanly.
#[tauri::command]
fn hide_pill_soft(app: AppHandle) -> Result<(), String> {
    win_hotkey::set_pill_visible(false);
    close_inbuilt_browser_internal(&app);
    let Some(pill_win) = app.get_webview_window("chat_pill") else {
        return Ok(());
    };
    let was_visible = pill_win.is_visible().unwrap_or(false);
    let _ = pill_win.set_ignore_cursor_events(true);

    #[cfg(target_os = "windows")]
    {
        let scale = pill_win.scale_factor().unwrap_or(1.0);
        let mut handled = false;
        let morph_state = app.state::<MorpherState>();
        if let Ok(guard) = morph_state.0.lock() {
            if let Some(morpher) = guard.as_ref() {
                if was_visible {
                    let live = morpher.live_rect();
                    morpher.collapse_and_hide(live.x, live.y, live.width, live.height, scale);
                    handled = true;
                }
            }
        }
        if !handled {
            if let Ok(hwnd) = pill_win.hwnd() {
                native_window::hide_window_clean(windows::Win32::Foundation::HWND(hwnd.0 as *mut _));
            }
            let _ = pill_win.hide();
        }
    }
    #[cfg(not(target_os = "windows"))]
    let _ = pill_win.hide();

    if was_visible {
        restore_previous_foreground(&app);
    }
    Ok(())
}

/// Smoothly blooms the Chat Pill back onto screen from soft-hide (or Toast click / Tray click).
#[tauri::command]
fn restore_pill_soft(app: AppHandle, width: Option<f64>, height: Option<f64>) -> Result<(), String> {
    capture_previous_foreground(&app);
    let pill_win = app
        .get_webview_window("chat_pill")
        .ok_or_else(|| "chat_pill window not found".to_string())?;
    let target_w_log = width.unwrap_or(466.0);
    let target_h_log = height.unwrap_or(60.0).clamp(60.0, 640.0);
    let (rest_x, rest_y, rest_w, rest_h, scale) =
        compute_pill_rect_for_size(&app, &pill_win, target_w_log, target_h_log);

    let _ = pill_win.set_always_on_top(true);
    let _ = pill_win.set_ignore_cursor_events(false);

    #[cfg(target_os = "windows")]
    {
        let morph_state = app.state::<MorpherState>();
        if let Ok(guard) = morph_state.0.lock() {
            if let Some(morpher) = guard.as_ref() {
                morpher.set_awake_flag(true);
                morpher.set_resting_y(rest_y);
                morpher.prepare_wake_orb(rest_x, rest_y, rest_w, rest_h, scale);
            }
        }
        let _ = pill_win.show();
        let _ = pill_win.unminimize();
        win_hotkey::set_pill_visible(true);
        focus_chat_pill_native(&app);
        if let Ok(guard) = morph_state.0.lock() {
            if let Some(morpher) = guard.as_ref() {
                morpher.start_wake_bloom(rest_x, rest_y, rest_w, rest_h);
            }
        }
        return Ok(());
    }

    #[cfg(not(target_os = "windows"))]
    {
        let _ = pill_win.set_position(Position::Physical(PhysicalPosition { x: rest_x, y: rest_y }));
        let _ = pill_win.set_size(LogicalSize::new(target_w_log, target_h_log));
        let _ = pill_win.show();
        win_hotkey::set_pill_visible(true);
        let _ = pill_win.set_focus();
        Ok(())
    }
}

/// Collapses and hides the Chat Pill when AIDEN enters Full Sleep (clearing session & tasks).
#[tauri::command]
fn hide_pill_sleep(app: AppHandle) -> Result<(), String> {
    win_hotkey::set_pill_visible(false);
    close_inbuilt_browser_internal(&app);
    apply_tray_activity_state(&app, false, None);
    let Some(pill_win) = app.get_webview_window("chat_pill") else {
        return Ok(());
    };
    let was_visible = pill_win.is_visible().unwrap_or(false);
    let _ = pill_win.set_ignore_cursor_events(true);

    #[cfg(target_os = "windows")]
    {
        let scale = pill_win.scale_factor().unwrap_or(1.0);
        let mut handled = false;
        let morph_state = app.state::<MorpherState>();
        if let Ok(guard) = morph_state.0.lock() {
            if let Some(morpher) = guard.as_ref() {
                morpher.set_awake_flag(false);
                if was_visible {
                    let live = morpher.live_rect();
                    morpher.collapse_and_hide(live.x, live.y, live.width, live.height, scale);
                    handled = true;
                }
            }
        }
        if !handled {
            if let Ok(hwnd) = pill_win.hwnd() {
                native_window::hide_window_clean(windows::Win32::Foundation::HWND(hwnd.0 as *mut _));
            }
            let _ = pill_win.hide();
        }
    }
    #[cfg(not(target_os = "windows"))]
    let _ = pill_win.hide();

    if was_visible {
        restore_previous_foreground(&app);
    }
    Ok(())
}

#[tauri::command]
fn set_tray_activity(app: AppHandle, working: bool, label: Option<String>) -> Result<(), String> {
    apply_tray_activity_state(&app, working, label.as_deref());
    Ok(())
}

#[tauri::command]
fn show_aiden_toast(app: AppHandle, title: String, body: String) -> Result<(), String> {
    let icon_path = app
        .state::<TrayActivityState>()
        .toast_icon_path
        .lock()
        .ok()
        .and_then(|g| g.clone());
    let app_for_click = app.clone();
    std::thread::spawn(move || {
        #[cfg(target_os = "windows")]
        let _mta = native_window::WinRtMtaGuard::enter();
        if let Err(err) = toast_notify::show_toast(&title, &body, icon_path.as_deref(), move || {
            let _ = app_for_click.emit_to("chat_pill", "aiden-restore-chat", serde_json::json!({}));
        }) {
            eprintln!("[TOAST] Failed to display Windows notification: {}", err);
        }
    });
    Ok(())
}

#[tauri::command]
fn set_chat_pill_state(
    app: AppHandle,
    is_awake: Option<bool>,
    is_dark_mode: Option<bool>,
    reply: Option<String>,
    expanded: Option<bool>,
) -> Result<(), String> {
    if let Some(pill_win) = app.get_webview_window("chat_pill") {
        let _ = pill_win.set_always_on_top(true);
        if let Some(is_dark) = is_dark_mode {
            #[cfg(target_os = "windows")]
            {
                if let Ok(hwnd) = pill_win.hwnd() {
                    let _ = native_window::apply_native_pill_chrome(hwnd, is_dark);
                }
            }
        }
        if let Some(awake) = is_awake {
            let _ = pill_win.set_ignore_cursor_events(!awake);
            let rect_info = compute_upper_third_pill_rect(&app, &pill_win);
            if awake {
                capture_previous_foreground(&app);
                #[cfg(target_os = "windows")]
                {
                    if let Some((rx, ry, rw, rh, scale)) = rect_info {
                        let morph_state = app.state::<MorpherState>();
                        if let Ok(guard) = morph_state.0.lock() {
                            if let Some(morpher) = guard.as_ref() {
                                morpher.prepare_wake_orb(rx, ry, rw, rh, scale);
                            }
                        }
                    } else {
                        center_chat_pill_in_upper_third(&app, &pill_win);
                    }
                }
                #[cfg(not(target_os = "windows"))]
                center_chat_pill_in_upper_third(&app, &pill_win);

                let _ = pill_win.show();
                let _ = pill_win.unminimize();
                win_hotkey::set_pill_visible(true);
                focus_chat_pill_native(&app);

                #[cfg(target_os = "windows")]
                if let Some((rx, ry, rw, rh, _)) = rect_info {
                    let morph_state = app.state::<MorpherState>();
                    if let Ok(guard) = morph_state.0.lock() {
                        if let Some(morpher) = guard.as_ref() {
                            morpher.start_wake_bloom(rx, ry, rw, rh);
                        }
                    }
                }
            } else {
                win_hotkey::set_pill_visible(false);
                let _ = pill_win.set_ignore_cursor_events(true);
                #[cfg(target_os = "windows")]
                {
                    let mut handled = false;
                    if let Some((rx, ry, rw, rh, scale)) = rect_info {
                        let morph_state = app.state::<MorpherState>();
                        if let Ok(guard) = morph_state.0.lock() {
                            if let Some(morpher) = guard.as_ref() {
                                morpher.collapse_and_hide(rx, ry, rw, rh, scale);
                                handled = true;
                            }
                        }
                    }
                    if !handled {
                        let _ = pill_win.hide();
                    }
                }
                #[cfg(not(target_os = "windows"))]
                let _ = pill_win.hide();
            }
        }
    }

    let payload = serde_json::json!({
        "isAwake": is_awake,
        "isDarkMode": is_dark_mode,
        "reply": reply,
        "expanded": expanded,
    });
    let _ = app.emit("chat-pill-sync", payload);
    Ok(())
}

#[tauri::command]
fn minimize_to_tray(app: AppHandle) {
    if let Some(window) = app.get_webview_window("main") {
        let _ = window.hide();
    }
}

#[tauri::command]
fn show_main_window(app: AppHandle) {
    if let Some(window) = app.get_webview_window("main") {
        let _ = window.show();
        let _ = window.unminimize();
        let _ = window.set_always_on_top(true);
        let _ = window.set_focus();
    }
}

#[cfg(test)]
mod migration_tests {
    use super::*;

    #[test]
    fn migrate_legacy_data_moves_files_preserves_existing_and_cleans_empty_dir() {
        let base = std::env::temp_dir().join(format!(
            "aiden_migrate_test_{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&base);
        let legacy = base.join("AidenAssistant");
        let app_root = base.join("AIDEN");

        std::fs::create_dir_all(legacy.join("browser_profile")).unwrap();
        std::fs::create_dir_all(legacy.join("icon_cache")).unwrap();
        std::fs::write(legacy.join("memory.json"), r#"{"general":["hi"]}"#).unwrap();
        std::fs::write(legacy.join("user_preferences.json"), r#"{"wake_shortcut":"ctrl+shift+space"}"#).unwrap();
        std::fs::write(legacy.join("browser_profile").join("cookies.dat"), b"cookie").unwrap();
        std::fs::write(legacy.join("icon_cache").join("abc.png"), b"png").unwrap();

        // Pre-populate one file in destination to verify we never overwrite existing data
        std::fs::create_dir_all(app_root.join("data")).unwrap();
        std::fs::write(app_root.join("data").join("recent_searches.json"), r#"{"keep":true}"#).unwrap();
        std::fs::write(legacy.join("recent_searches.json"), r#"{"old":true}"#).unwrap();

        let moved = migrate_legacy_data_between(&legacy, &app_root);
        assert!(moved);
        assert_eq!(
            std::fs::read_to_string(app_root.join("data").join("memory.json")).unwrap(),
            r#"{"general":["hi"]}"#
        );
        assert!(app_root.join("data").join("user_preferences.json").is_file());
        assert!(app_root.join("webview").join("browser_profile").join("cookies.dat").is_file());
        assert!(app_root.join("cache").join("icon_cache").join("abc.png").is_file());
        // Existing file must stay untouched
        assert_eq!(
            std::fs::read_to_string(app_root.join("data").join("recent_searches.json")).unwrap(),
            r#"{"keep":true}"#
        );
        // Legacy dir still has the skipped duplicate recent_searches.json, so it wasn't forcefully deleted
        assert!(legacy.exists());

        // Now remove the skipped file and re-run migration -> empty legacy dir gets cleaned up
        std::fs::remove_file(legacy.join("recent_searches.json")).unwrap();
        let moved_again = migrate_legacy_data_between(&legacy, &app_root);
        assert!(!moved_again);
        assert!(!legacy.exists());

        let _ = std::fs::remove_dir_all(&base);
    }
}

#[cfg_attr(mobile, tauri::mobile_entry_point)]
pub fn run() {
    // Migrate legacy %LOCALAPPDATA%\AidenAssistant files into %LOCALAPPDATA%\AIDEN before booting anything
    migrate_legacy_data_if_needed();

    tauri::Builder::default()
        .manage(BackendState(Mutex::new(None)))
        .manage(NativeHudState(Mutex::new(None)))
        .manage(MorpherState(std::sync::Mutex::new(None)))
        .manage(TrayActivityState {
            status_item: Mutex::new(None),
            base_icon: Mutex::new(None),
            working_icon: Mutex::new(None),
            toast_icon_path: Mutex::new(None),
            is_working: AtomicBool::new(false),
        })
        .manage(PrevForegroundState(Mutex::new(None)))
        .manage(AidenBrowserState {
            generation: Arc::new(AtomicU64::new(0)),
            is_fullscreen: Arc::new(AtomicBool::new(false)),
            is_dark_mode: Arc::new(AtomicBool::new(true)),
        })
        .plugin(tauri_plugin_opener::init())
        .setup(|app| {
            // Auto-boot Aiden backend & native C++ Direct3D Glass HUD automatically on app launch
            let state = app.state::<BackendState>();
            if !is_port_8765_active() {
                match spawn_aiden_backend(&state) {
                    Ok(pid) => println!("[BOOT] Auto-booted Aiden backend (PID: {}) on app launch", pid),
                    Err(e) => eprintln!("[BOOT] Failed to auto-boot Aiden backend on launch: {}", e),
                }
            }
            let hud_state = app.state::<NativeHudState>();
            ensure_native_hud_running(&hud_state);

            if let Some(window) = app.get_webview_window("main") {
                let _ = window.set_always_on_top(true);
            }

            // Position the floating Siri-style AI Pill in the upper quadrant/third of the screen
            if let Some(pill_win) = app.get_webview_window("chat_pill") {
                let _ = pill_win.set_always_on_top(true);
                let _ = pill_win.set_ignore_cursor_events(true);
                let _ = pill_win.hide();

                // 1. Center the pill window in the upper third first
                center_chat_pill_in_upper_third(&app.handle(), &pill_win);

                // Keep child Aiden Browser synced cleanly beneath the 44px bar (or 0,0 full-bleed in YouTube Fullscreen!)
                let app_for_resize = app.handle().clone();
                pill_win.on_window_event(move |event| {
                    if let WindowEvent::Resized(phys_size) = event {
                        sync_inbuilt_browser_bounds(&app_for_resize, *phys_size);
                    }
                });

                #[cfg(target_os = "windows")]
                {
                    if let Ok(hwnd) = pill_win.hwnd() {
                        let _ = native_window::apply_native_pill_chrome(hwnd, true);
                        // 2. Initialize Morpher AFTER window is centered so it captures the centered coordinates!
                        let morpher = native_window::WindowMorpher::new(hwnd);
                        let morph_state = app.state::<MorpherState>();
                        if let Ok(mut guard) = morph_state.0.lock() {
                            *guard = Some(morpher);
                        }
                        println!("[DWM] Native Pill Chrome and WindowMorpher attached to chat_pill!");
                    }
                }
            }

            // Native Alt+Space (Toggle: Wake/Sleep) & Esc (Hide) routed directly to C++ Direct3D Glass HUD
            {
                let win_app_handle = app.handle().clone();
                win_hotkey::start_hook(move |ev| match ev {
                    win_hotkey::HotkeyEvent::Toggle => {
                        let hud_state = win_app_handle.state::<NativeHudState>();
                        ensure_native_hud_running(&hud_state);
                        #[cfg(target_os = "windows")]
                        {
                            if !post_native_hud_message(WM_AIDEN_TOGGLE) {
                                // Give freshly spawned HUD a brief moment to register its window
                                std::thread::spawn(move || {
                                    for _ in 0..15 {
                                        std::thread::sleep(Duration::from_millis(40));
                                        if post_native_hud_message(WM_AIDEN_SHOW) {
                                            break;
                                        }
                                    }
                                });
                            }
                        }
                    }
                    win_hotkey::HotkeyEvent::Standby => {
                        win_hotkey::set_pill_visible(false);
                        #[cfg(target_os = "windows")]
                        {
                            let _ = post_native_hud_message(WM_AIDEN_HIDE);
                        }
                    }
                });
            }

            // Context menu with Open, Active Agent status/Open Chat, quick engine controls, and Exit
            let open_item = MenuItem::with_id(app, "open", "Open Launcher", true, None::<&str>)?;
            let activity_item = MenuItem::with_id(app, "tray_activity", "Open Chat", true, None::<&str>)?;
            let sep1 = PredefinedMenuItem::separator(app)?;
            let boot_item = MenuItem::with_id(app, "boot_up", "Boot up", true, None::<&str>)?;
            let restart_item = MenuItem::with_id(app, "restart", "Restart", true, None::<&str>)?;
            let shutdown_item = MenuItem::with_id(app, "shutdown", "Shutdown", true, None::<&str>)?;
            let sep2 = PredefinedMenuItem::separator(app)?;
            let exit_item = MenuItem::with_id(app, "exit", "Exit", true, None::<&str>)?;
            let tray_menu = Menu::with_items(
                app,
                &[
                    &open_item,
                    &activity_item,
                    &sep1,
                    &boot_item,
                    &restart_item,
                    &shutdown_item,
                    &sep2,
                    &exit_item,
                ],
            )?;

            if let Ok(mut guard) = app.state::<TrayActivityState>().status_item.lock() {
                *guard = Some(activity_item.clone());
            }

            let mut tray_builder = TrayIconBuilder::with_id("aiden-tray")
                .tooltip("AIDEN")
                .menu(&tray_menu)
                .show_menu_on_left_click(false)
                .on_menu_event(|app, event| match event.id.as_ref() {
                    "open" => {
                        if let Some(window) = app.get_webview_window("main") {
                            let _ = window.show();
                            let _ = window.unminimize();
                            let _ = window.set_always_on_top(true);
                            let _ = window.set_focus();
                        }
                    }
                    "tray_activity" => {
                        let hud_state = app.state::<NativeHudState>();
                        ensure_native_hud_running(&hud_state);
                        #[cfg(target_os = "windows")]
                        {
                            let _ = post_native_hud_message(WM_AIDEN_SHOW);
                        }
                    }
                    "boot_up" => {
                        let app_handle = app.clone();
                        std::thread::spawn(move || {
                            let state = app_handle.state::<BackendState>();
                            match perform_boot_aiden(&app_handle, &state) {
                                Ok(res) => println!("[TRAY] Boot up: {}", res["status"]),
                                Err(e) => eprintln!("[TRAY] Boot up failed: {}", e),
                            }
                        });
                    }
                    "restart" => {
                        let app_handle = app.clone();
                        std::thread::spawn(move || {
                            let state = app_handle.state::<BackendState>();
                            match perform_restart_aiden(&app_handle, &state) {
                                Ok(res) => println!("[TRAY] Restart: {}", res["status"]),
                                Err(e) => eprintln!("[TRAY] Restart failed: {}", e),
                            }
                        });
                    }
                    "shutdown" => {
                        let app_handle = app.clone();
                        std::thread::spawn(move || {
                            let state = app_handle.state::<BackendState>();
                            let _ = perform_shutdown_aiden(&app_handle, &state);
                            println!("[TRAY] Shutdown completed.");
                        });
                    }
                    "exit" => {
                        win_hotkey::stop_hook();
                        close_inbuilt_browser_internal(app);
                        let hud_state = app.state::<NativeHudState>();
                        stop_native_hud(&hud_state);
                        let state = app.state::<BackendState>();
                        stop_all_aiden_processes(&state);
                        if let Some(pill_win) = app.get_webview_window("chat_pill") {
                            let _ = pill_win.destroy();
                        }
                        if let Some(main_win) = app.get_webview_window("main") {
                            let _ = main_win.destroy();
                        }
                        app.exit(0);
                    }
                    _ => {}
                })
                .on_tray_icon_event(|tray, event| {
                    // Left click on tray restores/shows the app
                    if let TrayIconEvent::Click {
                        button: MouseButton::Left,
                        button_state: MouseButtonState::Up,
                        ..
                    } = event
                    {
                        let app = tray.app_handle();
                        if let Some(window) = app.get_webview_window("main") {
                            let _ = window.show();
                            let _ = window.unminimize();
                            let _ = window.set_always_on_top(true);
                            let _ = window.set_focus();
                        }
                    }
                });

            if let Some(icon) = app.default_window_icon() {
                let owned_base = tauri::image::Image::new_owned(
                    icon.rgba().to_vec(),
                    icon.width(),
                    icon.height(),
                );
                let working_icon = build_working_tray_icon(&owned_base);
                let toast_icon_path = ensure_toast_icon_png(&owned_base);
                toast_notify::ensure_aumid_registered(toast_icon_path.as_deref());
                {
                    let tray_state = app.state::<TrayActivityState>();
                    if let Ok(mut g) = tray_state.base_icon.lock() {
                        *g = Some(owned_base.clone());
                    }
                    if let Ok(mut g) = tray_state.working_icon.lock() {
                        *g = Some(working_icon);
                    }
                    if let Ok(mut g) = tray_state.toast_icon_path.lock() {
                        *g = toast_icon_path;
                    }
                }
                tray_builder = tray_builder.icon(owned_base);
            }

            let _tray = tray_builder.build(app)?;

            Ok(())
        })
        .invoke_handler(tauri::generate_handler![
            minimize_to_tray,
            show_main_window,
            save_openai_key,
            check_openai_key,
            save_gemini_key,
            check_gemini_key,
            save_gmail_credentials,
            get_gmail_status,
            get_calendar_status,
            start_calendar_oauth,
            save_calendar_client_credentials,
            disconnect_calendar,
            delete_calendar_client_credentials,
            get_spotify_status,
            start_spotify_oauth,
            save_spotify_client_credentials,
            disconnect_spotify,
            delete_spotify_client_credentials,
            get_user_preferences,
            save_user_preferences,
            get_user_memories,
            save_user_memories,
            set_chat_pill_state,
            morph_pill,
            set_pill_theme,
            hide_chat_pill,
            resize_chat_pill,
            set_chat_pill_size,
            animate_chat_pill_shape,
            hide_pill_soft,
            restore_pill_soft,
            hide_pill_sleep,
            set_tray_activity,
            show_aiden_toast,
            set_win_key_override,
            get_win_key_override,
            boot_aiden,
            shutdown_aiden,
            restart_aiden,
            get_aiden_status,
            get_windows_accent_color,
            open_inbuilt_browser,
            close_inbuilt_browser,
            browser_navigate_action,
            browser_scroll_action
        ])
        .run(tauri::generate_context!())
        .expect("error while running tauri application");
}
