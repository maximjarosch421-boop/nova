// Kein Konsolenfenster unter Windows
#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

mod osc;

use std::net::UdpSocket;
use std::sync::Mutex;

struct OscState(Mutex<Option<UdpSocket>>);

/// Schickt eine OSC-Nachricht an ein Lichtprogramm (z. B. Daslight 5 auf diesem PC)
#[tauri::command]
fn osc_send(state: tauri::State<OscState>, host: String, port: u16, address: String, values: Vec<f32>) -> Result<(), String> {
    if !address.starts_with('/') || address.len() > 200 {
        return Err("ungültige OSC-Adresse".into());
    }
    let mut guard = state.0.lock().map_err(|e| e.to_string())?;
    if guard.is_none() {
        *guard = Some(UdpSocket::bind("0.0.0.0:0").map_err(|e| e.to_string())?);
    }
    let sock = guard.as_ref().unwrap();
    osc::send(sock, &host, port, &address, &values).map_err(|e| e.to_string())?;
    Ok(())
}

fn main() {
    tauri::Builder::default()
        .manage(OscState(Mutex::new(None)))
        .invoke_handler(tauri::generate_handler![osc_send])
        .run(tauri::generate_context!())
        .expect("NOVA Simulator konnte nicht starten");
}
