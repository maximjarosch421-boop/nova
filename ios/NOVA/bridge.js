// NOVA – Web-Bluetooth für die iPhone-App (leitet an CoreBluetooth weiter)
(function () {
  if (!window.webkit || !window.webkit.messageHandlers || !window.webkit.messageHandlers.nova) return;
  window.NOVA_APP = true;
  window.NOVA_CAPS = ['rssi', 'share', 'notify', 'activity', 'activityTest', 'cfg'];
  var pending = {}, seq = 0, devices = {}, chars = {};

  function call(cmd, args) {
    return new Promise(function (res, rej) {
      var id = ++seq;
      pending[id] = { res: res, rej: rej };
      window.webkit.messageHandlers.nova.postMessage({ id: id, cmd: cmd, args: args || {} });
    });
  }
  window.__novaResolve = function (id, ok, val) {
    var p = pending[id]; if (!p) return; delete pending[id];
    if (ok) p.res(val);
    else { var e = new Error((val && val.message) || 'Bluetooth-Fehler'); e.name = (val && val.name) || 'NetworkError'; p.rej(e); }
  };

  function norm(u) {
    u = String(u).toLowerCase();
    if (/^[0-9a-f]{4}$/.test(u)) u = '0000' + u + '-0000-1000-8000-00805f9b34fb';
    if (/^[0-9a-f]{8}$/.test(u)) u = u + '-0000-1000-8000-00805f9b34fb';
    return u;
  }
  function b64ToDV(b) {
    var s = atob(b || ''), a = new Uint8Array(s.length);
    for (var i = 0; i < s.length; i++) a[i] = s.charCodeAt(i);
    return new DataView(a.buffer);
  }
  function toB64(v) {
    var a = v instanceof ArrayBuffer ? new Uint8Array(v) : new Uint8Array(v.buffer, v.byteOffset || 0, v.byteLength);
    var s = '', CH = 0x8000;
    for (var i = 0; i < a.length; i += CH) s += String.fromCharCode.apply(null, a.subarray(i, i + CH));
    return btoa(s);
  }

  function ET() { this._l = {}; }
  ET.prototype.addEventListener = function (t, f) { (this._l[t] = this._l[t] || []).push(f); };
  ET.prototype.removeEventListener = function (t, f) { this._l[t] = (this._l[t] || []).filter(function (x) { return x !== f; }); };
  ET.prototype.dispatchEvent = function (e) {
    var self = this; (this._l[e.type] || []).forEach(function (f) { f.call(self, e); });
    var h = this['on' + e.type]; if (typeof h === 'function') h.call(this, e); return true;
  };

  function Char(dev, svc, uuid, props) {
    ET.call(this); this.service = svc; this.uuid = uuid; this.properties = props || {}; this.value = null; this._d = dev;
    chars[dev.id + '|' + svc.uuid + '|' + uuid] = this;
  }
  Char.prototype = Object.create(ET.prototype);
  Char.prototype._a = function (x) { x = x || {}; x.id = this._d.id; x.s = this.service.uuid; x.c = this.uuid; return x; };
  Char.prototype.readValue = function () { var self = this; return call('read', this._a()).then(function (b) { self.value = b64ToDV(b); return self.value; }); };
  Char.prototype.writeValueWithResponse = function (v) { return call('write', this._a({ v: toB64(v), r: true })).then(function () {}); };
  Char.prototype.writeValueWithoutResponse = function (v) { return call('write', this._a({ v: toB64(v), r: false })).then(function () {}); };
  Char.prototype.writeValue = Char.prototype.writeValueWithResponse;
  Char.prototype.startNotifications = function () { var self = this; return call('notify', this._a({ on: true })).then(function () { return self; }); };
  Char.prototype.stopNotifications = function () { var self = this; return call('notify', this._a({ on: false })).then(function () { return self; }); };

  function Svc(dev, uuid) { this.device = dev; this.uuid = uuid; this.isPrimary = true; }
  Svc.prototype.getCharacteristic = function (u) {
    var self = this; u = norm(u);
    return call('char', { id: this.device.id, s: this.uuid, c: u }).then(function (props) {
      return chars[self.device.id + '|' + self.uuid + '|' + u] || new Char(self.device, self, u, props);
    });
  };

  function Gatt(dev) { this.device = dev; this.connected = false; }
  Gatt.prototype.connect = function () { var self = this; return call('connect', { id: this.device.id }).then(function () { self.connected = true; return self; }); };
  Gatt.prototype.disconnect = function () { call('disconnect', { id: this.device.id }).catch(function () {}); };
  Gatt.prototype.getPrimaryService = function (u) {
    var self = this; u = norm(u);
    return call('service', { id: this.device.id, s: u }).then(function () { return new Svc(self.device, u); });
  };

  function Dev(id, name) { ET.call(this); this.id = id; this.name = name || null; this.gatt = new Gatt(this); devices[id] = this; }
  Dev.prototype = Object.create(ET.prototype);
  Dev.prototype.readRSSI = function () { return call('rssi', { id: this.id }); };
  function dev(id, name) { var d = devices[id] || new Dev(id, name); if (name) d.name = name; return d; }

  window.__novaEvent = function (type, d) {
    if (type === 'disc') {
      var dv = devices[d.id];
      if (dv) { dv.gatt.connected = false; dv.dispatchEvent({ type: 'gattserverdisconnected', target: dv }); }
    } else if (type === 'val') {
      var c = chars[d.id + '|' + d.s + '|' + d.c];
      if (c) { c.value = b64ToDV(d.v); c.dispatchEvent({ type: 'characteristicvaluechanged', target: c }); }
    }
  };

  var bt = {
    requestDevice: function (o) {
      o = o || {}; var svcs = [], prefix = [];
      (o.filters || []).forEach(function (f) {
        (f.services || []).forEach(function (s) { svcs.push(norm(s)); });
        if (f.namePrefix) prefix.push(f.namePrefix);
        if (f.name) prefix.push(f.name);
      });
      return call('request', { services: svcs, all: !!o.acceptAllDevices, prefix: prefix }).then(function (r) { return dev(r.id, r.name); });
    },
    getDevices: function () { return call('devices', {}).then(function (r) { return r.map(function (x) { return dev(x.id, x.name); }); }); },
    getAvailability: function () { return Promise.resolve(true); },
    addEventListener: function () {}, removeEventListener: function () {}
  };
  // weitere Funktionen der iPhone-App (Teilen, Mitteilungen, Dynamic Island)
  window.novaNative = function (cmd, args) { return call(cmd, args || {}); };
  try { Object.defineProperty(navigator, 'bluetooth', { value: bt, configurable: true }); } catch (e) { navigator.bluetooth = bt; }
})();
