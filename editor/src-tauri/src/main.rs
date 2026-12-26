#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

mod bridge;

#[tauri::command]
async fn run_document(source: String) -> Result<String, String> {
    tauri::async_runtime::spawn_blocking(move || {
        bridge::ffi::run_document(&source).map_err(|error| error.to_string())
    })
    .await
    .map_err(|error| error.to_string())?
}

fn main() {
    tauri::Builder::default()
        .invoke_handler(tauri::generate_handler![run_document])
        .run(tauri::generate_context!())
        .expect("failed to launch Hazar Editor");
}
