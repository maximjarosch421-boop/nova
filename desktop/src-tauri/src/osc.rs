// Minimaler OSC-Sender (UDP) – für Daslight 5 und andere Lichtprogramme
use std::net::UdpSocket;

fn pad(v: &mut Vec<u8>) {
    v.push(0);
    while v.len() % 4 != 0 {
        v.push(0);
    }
}

fn osc_str(v: &mut Vec<u8>, s: &str) {
    v.extend_from_slice(s.as_bytes());
    pad(v);
}

/// Baut eine OSC-Nachricht: Adresse + nur Float-Argumente
pub fn encode(address: &str, values: &[f32]) -> Vec<u8> {
    let mut buf = Vec::new();
    osc_str(&mut buf, address);
    let mut tags = String::from(",");
    for _ in values {
        tags.push('f');
    }
    osc_str(&mut buf, &tags);
    for f in values {
        buf.extend_from_slice(&f.to_be_bytes());
    }
    buf
}

pub fn send(sock: &UdpSocket, host: &str, port: u16, address: &str, values: &[f32]) -> std::io::Result<usize> {
    sock.send_to(&encode(address, values), (host, port))
}
