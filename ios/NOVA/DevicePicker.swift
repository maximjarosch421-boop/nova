import UIKit
import CoreBluetooth

/// Liste der Bluetooth-Geräte in der Nähe (wie das Auswahlfenster in Bluefy).
final class DevicePicker: UITableViewController {
    var onPick: ((CBPeripheral) -> Void)?
    var onCancel: (() -> Void)?
    private var items: [(p: CBPeripheral, name: String, rssi: Int)] = []
    private var done = false

    func name(for p: CBPeripheral) -> String { items.first { $0.p.identifier == p.identifier }?.name ?? p.name ?? "Gerät" }

    override func viewDidLoad() {
        super.viewDidLoad()
        title = "Gerät wählen"
        tableView.backgroundColor = UIColor(red: 0.05, green: 0.055, blue: 0.07, alpha: 1)
        navigationItem.leftBarButtonItem = UIBarButtonItem(barButtonSystemItem: .cancel, target: self, action: #selector(cancel))
        let spin = UIActivityIndicatorView(style: .medium); spin.startAnimating()
        navigationItem.rightBarButtonItem = UIBarButtonItem(customView: spin)
    }

    override func viewDidDisappear(_ animated: Bool) {
        super.viewDidDisappear(animated)
        if !done { done = true; onCancel?() }       // Sheet nach unten gewischt
    }

    @objc private func cancel() { dismiss(animated: true) }

    func add(_ p: CBPeripheral, name: String?, rssi: Int) {
        let n = name ?? "Unbekannt"
        if let i = items.firstIndex(where: { $0.p.identifier == p.identifier }) {
            items[i].rssi = rssi; if name != nil { items[i].name = n }
        } else {
            items.append((p, n, rssi))
        }
        // NOVA-Geräte zuerst, dann nach Signalstärke
        items.sort { a, b in
            let an = a.name.hasPrefix("JoyorS5") || a.name.hasPrefix("NOVA"), bn = b.name.hasPrefix("JoyorS5") || b.name.hasPrefix("NOVA")
            return an != bn ? an : a.rssi > b.rssi
        }
        tableView.reloadData()
    }

    override func numberOfSections(in tableView: UITableView) -> Int { 1 }
    override func tableView(_ tv: UITableView, numberOfRowsInSection s: Int) -> Int { items.count }
    override func tableView(_ tv: UITableView, titleForHeaderInSection s: Int) -> String? { items.isEmpty ? "Suche Geräte …" : "Geräte in der Nähe" }

    override func tableView(_ tv: UITableView, cellForRowAt ip: IndexPath) -> UITableViewCell {
        let c = UITableViewCell(style: .subtitle, reuseIdentifier: nil)
        let it = items[ip.row]
        var cfg = c.defaultContentConfiguration()
        cfg.text = it.name
        cfg.secondaryText = it.rssi != 0 ? "Signal \(it.rssi) dBm" : "verbunden"
        cfg.image = UIImage(systemName: it.name.hasPrefix("JoyorS5") || it.name.hasPrefix("NOVA") ? "scooter" : "dot.radiowaves.left.and.right")
        cfg.imageProperties.tintColor = UIColor(red: 0.3, green: 0.55, blue: 1, alpha: 1)
        c.contentConfiguration = cfg
        c.backgroundColor = UIColor(red: 0.09, green: 0.1, blue: 0.12, alpha: 1)
        return c
    }

    override func tableView(_ tv: UITableView, didSelectRowAt ip: IndexPath) {
        let p = items[ip.row].p
        done = true
        dismiss(animated: true) { [weak self] in self?.onPick?(p) }
    }
}
