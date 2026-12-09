//! Native Windows 10/11 Toast Notifications with in-process click-to-restore callback.
//! Registers a per-user HKCU AppUserModelId (`com.aiden.assistant`) so WinRT ToastNotification
//! displays AIDEN's name and icon cleanly without requiring admin elevation or MSIX packaging.

#[cfg(target_os = "windows")]
mod imp {
    use std::collections::VecDeque;
    use std::path::Path;
    use std::sync::{Mutex, OnceLock};

    use windows::core::{IInspectable, HSTRING, PCWSTR};
    use windows::Data::Xml::Dom::XmlDocument;
    use windows::Foundation::TypedEventHandler;
    use windows::UI::Notifications::{ToastNotification, ToastNotificationManager};
    use windows::Win32::System::Registry::{
        RegCloseKey, RegCreateKeyW, RegSetValueExW, HKEY, HKEY_CURRENT_USER, REG_SZ,
    };

    const AUMID: &str = "com.aiden.assistant";

    // Keep recent ToastNotification handles alive so their Activated event callbacks remain valid
    // if the user clicks a toast sitting in Windows Notification Center later.
    #[allow(dead_code)]
    struct ActiveToastSlot(ToastNotification);
    unsafe impl Send for ActiveToastSlot {}

    static ACTIVE_TOASTS: OnceLock<Mutex<VecDeque<ActiveToastSlot>>> = OnceLock::new();

    fn to_wide_null(s: &str) -> Vec<u16> {
        s.encode_utf16().chain(std::iter::once(0)).collect()
    }

    fn set_reg_sz(hkey: HKEY, name: &str, value: &str) {
        let name_w = to_wide_null(name);
        let val_w = to_wide_null(value);
        let bytes = unsafe {
            std::slice::from_raw_parts(val_w.as_ptr() as *const u8, val_w.len() * 2)
        };
        unsafe {
            let _ = RegSetValueExW(
                hkey,
                PCWSTR(name_w.as_ptr()),
                Some(0),
                REG_SZ,
                Some(bytes),
            );
        }
    }

    /// Registers `HKCU\Software\Classes\AppUserModelId\com.aiden.assistant` for native toasts.
    pub fn ensure_aumid_registered(icon_path: Option<&Path>) {
        let subkey_w = to_wide_null(&format!("Software\\Classes\\AppUserModelId\\{}", AUMID));
        let mut hkey = HKEY::default();
        let status = unsafe {
            RegCreateKeyW(
                HKEY_CURRENT_USER,
                PCWSTR(subkey_w.as_ptr()),
                &mut hkey,
            )
        };
        if status.is_ok() {
            set_reg_sz(hkey, "DisplayName", "AIDEN Assistant");
            set_reg_sz(hkey, "IconBackgroundColor", "FF18181B");
            if let Some(p) = icon_path {
                if let Some(p_str) = p.to_str() {
                    set_reg_sz(hkey, "IconUri", p_str);
                }
            }
            unsafe {
                let _ = RegCloseKey(hkey);
            }
        }
    }

    fn escape_xml(input: &str) -> String {
        let mut out = String::with_capacity(input.len() + 16);
        for ch in input.chars() {
            match ch {
                '&' => out.push_str("&amp;"),
                '<' => out.push_str("&lt;"),
                '>' => out.push_str("&gt;"),
                '"' => out.push_str("&quot;"),
                '\'' => out.push_str("&apos;"),
                c if c.is_control() && c != '\n' && c != '\r' && c != '\t' => {}
                c => out.push(c),
            }
        }
        out
    }

    pub fn show_toast<F>(title: &str, body: &str, icon_path: Option<&Path>, on_activate: F) -> Result<(), String>
    where
        F: Fn() + Send + Sync + 'static,
    {
        ensure_aumid_registered(icon_path);

        let clean_title = escape_xml(title.trim());
        let clean_body = escape_xml(body.trim());
        let icon_xml = icon_path
            .and_then(|p| p.to_str())
            .filter(|s| !s.is_empty())
            .map(|p| {
                format!(
                    "<image placement=\"appLogoOverride\" hint-crop=\"circle\" src=\"{}\"/>",
                    escape_xml(p)
                )
            })
            .unwrap_or_default();

        let xml_str = format!(
            "<toast launch=\"aiden:restore\" activationType=\"foreground\">\
                <visual>\
                    <binding template=\"ToastGeneric\">\
                        {}\
                        <text>{}</text>\
                        <text>{}</text>\
                    </binding>\
                </visual>\
            </toast>",
            icon_xml,
            if clean_title.is_empty() { "AIDEN" } else { &clean_title },
            clean_body
        );

        let doc = XmlDocument::new().map_err(|e| format!("XmlDocument::new failed: {e}"))?;
        doc.LoadXml(&HSTRING::from(xml_str))
            .map_err(|e| format!("XmlDocument::LoadXml failed: {e}"))?;

        let toast = ToastNotification::CreateToastNotification(&doc)
            .map_err(|e| format!("CreateToastNotification failed: {e}"))?;

        let handler = TypedEventHandler::<ToastNotification, IInspectable>::new(move |_sender, _args| {
            on_activate();
            Ok(())
        });
        let _ = toast.Activated(&handler);

        let notifier = ToastNotificationManager::CreateToastNotifierWithId(&HSTRING::from(AUMID))
            .map_err(|e| format!("CreateToastNotifierWithId failed: {e}"))?;
        notifier
            .Show(&toast)
            .map_err(|e| format!("ToastNotifier::Show failed: {e}"))?;

        let store = ACTIVE_TOASTS.get_or_init(|| Mutex::new(VecDeque::new()));
        if let Ok(mut guard) = store.lock() {
            guard.push_back(ActiveToastSlot(toast));
            while guard.len() > 8 {
                guard.pop_front();
            }
        }

        Ok(())
    }
}

#[cfg(target_os = "windows")]
pub use imp::{ensure_aumid_registered, show_toast};

#[cfg(not(target_os = "windows"))]
pub fn ensure_aumid_registered(_icon_path: Option<&std::path::Path>) {}

#[cfg(not(target_os = "windows"))]
pub fn show_toast<F>(_title: &str, _body: &str, _icon_path: Option<&std::path::Path>, _on_activate: F) -> Result<(), String>
where
    F: Fn() + Send + Sync + 'static,
{
    Ok(())
}
