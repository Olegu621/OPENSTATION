package com.openstation.mobile

/**
 * Injected as `<script src="/__osm_bridge.js"></script>` at the top of `<head>` for all
 * HTML pages served from `http://openstation.local/`.
 *
 * Transparently bridges every `fetch("/api/...")` and `new WebSocket(".../ws")` through
 * `window.OpenStationNative` so 100% of the OpenStation Web Panel works identically over
 * zero-config Bluetooth (even with no Wi-Fi!) and over LAN Wi-Fi.
 */
object WebBridgeJs {
    val SCRIPT: String = """
        (function () {
          if (window.__OSM_BRIDGE_ACTIVE__) return;
          window.__OSM_BRIDGE_ACTIVE__ = true;

          var nativeBridge = window.OpenStationNative;
          var origFetch = window.fetch ? window.fetch.bind(window) : null;
          var origWS = window.WebSocket;
          var nextReqId = 1;
          var pendingReqs = Object.create(null);

          function isStationApiUrl(rawUrl) {
            try {
              var u = new URL(String(rawUrl), window.location.href);
              if (u.origin !== window.location.origin) return false;
              return u.pathname.indexOf('/api/') === 0;
            } catch (e) {
              var s = String(rawUrl || '');
              return s.indexOf('/api/') === 0 || s.indexOf('api/') === 0;
            }
          }

          function extractPathWithQuery(rawUrl) {
            try {
              var u = new URL(String(rawUrl), window.location.href);
              return u.pathname + (u.search || '');
            } catch (e) {
              var s = String(rawUrl || '');
              return s.charAt(0) === '/' ? s : ('/' + s);
            }
          }

          function bytesToBase64(bytes) {
            var chunk = 0x8000;
            var parts = [];
            for (var i = 0; i < bytes.length; i += chunk) {
              parts.push(String.fromCharCode.apply(null, bytes.subarray(i, i + chunk)));
            }
            return btoa(parts.join(''));
          }

          function encodeBodyAsync(body) {
            if (body == null) return Promise.resolve({ text: '', b64: false });
            if (typeof body === 'string') return Promise.resolve({ text: body, b64: false });
            if (typeof URLSearchParams !== 'undefined' && body instanceof URLSearchParams) {
              return Promise.resolve({ text: body.toString(), b64: false });
            }
            if (body instanceof ArrayBuffer) {
              return Promise.resolve({ text: bytesToBase64(new Uint8Array(body)), b64: true });
            }
            if (ArrayBuffer.isView(body)) {
              var view = new Uint8Array(body.buffer, body.byteOffset, body.byteLength);
              return Promise.resolve({ text: bytesToBase64(view), b64: true });
            }
            if (typeof Blob !== 'undefined' && body instanceof Blob) {
              return new Promise(function (resolve, reject) {
                var fr = new FileReader();
                fr.onload = function () {
                  var res = String(fr.result || '');
                  var comma = res.indexOf(',');
                  resolve({ text: comma >= 0 ? res.slice(comma + 1) : '', b64: true });
                };
                fr.onerror = function () { reject(new Error('Blob read failed')); };
                fr.readAsDataURL(body);
              });
            }
            return Promise.resolve({ text: String(body), b64: false });
          }

          function base64ToUint8(b64) {
            var bin = atob(b64 || '');
            var arr = new Uint8Array(bin.length);
            for (var i = 0; i < bin.length; i++) arr[i] = bin.charCodeAt(i);
            return arr;
          }

          window.__osmNotifyApi = function (reqId) {
            var entry = pendingReqs[reqId];
            if (!entry) return;
            delete pendingReqs[reqId];
            try {
              var raw = nativeBridge.takeResponse(reqId);
              if (!raw) {
                entry.reject(new TypeError('Empty bridge response'));
                return;
              }
              var obj = JSON.parse(raw);
              var status = obj.s || 200;
              var ct = obj.ct || 'application/json';
              var bodyPayload = obj.b64 ? base64ToUint8(obj.b || '') : (obj.b || '');
              var headers = new Headers({ 'Content-Type': ct });
              var resp = new Response(
                (status === 204 || status === 304) ? null : bodyPayload,
                { status: status, headers: headers }
              );
              entry.resolve(resp);
            } catch (err) {
              entry.reject(err);
            }
          };

          if (nativeBridge && origFetch) {
            window.fetch = function (input, init) {
              var url = (typeof input === 'string') ? input : (input && input.url ? input.url : String(input));
              if (!isStationApiUrl(url)) {
                return origFetch(input, init);
              }
              var opts = init || {};
              var method = String(opts.method || (input && input.method) || 'GET').toUpperCase();
              var contentType = 'application/json';
              var hdrs = opts.headers || (input && input.headers);
              if (hdrs) {
                try {
                  var hObj = new Headers(hdrs);
                  var ct = hObj.get('Content-Type') || hObj.get('content-type');
                  if (ct) contentType = ct;
                } catch (e) {}
              }
              var pathWithQuery = extractPathWithQuery(url);

              return encodeBodyAsync(opts.body).then(function (enc) {
                return new Promise(function (resolve, reject) {
                  var id = nextReqId++;
                  if (opts.signal) {
                    if (opts.signal.aborted) {
                      reject(new DOMException('Aborted', 'AbortError'));
                      return;
                    }
                    opts.signal.addEventListener('abort', function () {
                      if (pendingReqs[id]) {
                        delete pendingReqs[id];
                        reject(new DOMException('Aborted', 'AbortError'));
                      }
                    }, { once: true });
                  }
                  pendingReqs[id] = { resolve: resolve, reject: reject };
                  nativeBridge.apiRequest(id, method, pathWithQuery, contentType, enc.text, enc.b64);
                });
              });
            };
          }

          // Virtual WebSocket bridged to native LAN WebSocket or Bluetooth live status poller
          var sockets = Object.create(null);
          var nextWsId = 1;

          function BridgeWebSocket(url, protocols) {
            var u;
            try { u = new URL(String(url), window.location.href); } catch (e) { u = null; }
            var isLocalWs = u && u.host === window.location.host && u.pathname === '/ws';
            if (!isLocalWs || !nativeBridge) {
              return new origWS(url, protocols);
            }

            var self = this;
            this.url = String(url);
            this.readyState = 0; // CONNECTING
            this.protocol = '';
            this.extensions = '';
            this.bufferedAmount = 0;
            this.binaryType = 'blob';
            this.onopen = null;
            this.onmessage = null;
            this.onerror = null;
            this.onclose = null;
            this._listeners = { open: [], message: [], error: [], close: [] };
            this._id = nextWsId++;
            sockets[this._id] = this;

            setTimeout(function () {
              if (self.readyState !== 0) return;
              self.readyState = 1; // OPEN
              nativeBridge.wsOpen(self._id);
              self._emit('open', { type: 'open', target: self });
            }, 25);
          }

          BridgeWebSocket.CONNECTING = 0;
          BridgeWebSocket.OPEN = 1;
          BridgeWebSocket.CLOSING = 2;
          BridgeWebSocket.CLOSED = 3;
          BridgeWebSocket.prototype.CONNECTING = 0;
          BridgeWebSocket.prototype.OPEN = 1;
          BridgeWebSocket.prototype.CLOSING = 2;
          BridgeWebSocket.prototype.CLOSED = 3;

          BridgeWebSocket.prototype.addEventListener = function (type, fn) {
            if (this._listeners[type] && typeof fn === 'function') {
              this._listeners[type].push(fn);
            }
          };
          BridgeWebSocket.prototype.removeEventListener = function (type, fn) {
            var arr = this._listeners[type];
            if (!arr) return;
            var idx = arr.indexOf(fn);
            if (idx >= 0) arr.splice(idx, 1);
          };
          BridgeWebSocket.prototype._emit = function (type, ev) {
            var prop = this['on' + type];
            if (typeof prop === 'function') {
              try { prop.call(this, ev); } catch (e) {}
            }
            var arr = this._listeners[type];
            if (arr) {
              var copy = arr.slice();
              for (var i = 0; i < copy.length; i++) {
                try { copy[i].call(this, ev); } catch (e) {}
              }
            }
          };
          BridgeWebSocket.prototype.send = function (data) {
            if (this.readyState !== 1 || !nativeBridge) return;
            nativeBridge.wsSend(this._id, String(data || ''));
          };
          BridgeWebSocket.prototype.close = function () {
            if (this.readyState >= 2) return;
            this.readyState = 3;
            delete sockets[this._id];
            if (nativeBridge) nativeBridge.wsClose(this._id);
            this._emit('close', { type: 'close', code: 1000, reason: '', wasClean: true, target: this });
          };

          window.__osmFlushWs = function () {
            if (!nativeBridge) return;
            while (true) {
              var msg = nativeBridge.takeWsMessage();
              if (!msg) break;
              var keys = Object.keys(sockets);
              for (var i = 0; i < keys.length; i++) {
                var s = sockets[keys[i]];
                if (s && s.readyState === 1) {
                  s._emit('message', { type: 'message', data: msg, target: s });
                }
              }
            }
          };

          if (nativeBridge && origWS) {
            window.WebSocket = BridgeWebSocket;
          }

          // Inject convenient "Wi-Fi станции" button inside the Web Panel's System tab as well
          function injectWifiCardIfMissing() {
            if (!nativeBridge || document.getElementById('osmWifiSetupCard')) return;
            var sysSec = document.getElementById('tab-system') || document.getElementById('sec-system');
            if (!sysSec) return;
            var card = document.createElement('div');
            card.id = 'osmWifiSetupCard';
            card.className = 'card';
            card.style.marginBottom = '14px';
            card.innerHTML =
              '<div style="display:flex;align-items:center;justify-content:space-between;gap:12px;flex-wrap:wrap">' +
                '<div>' +
                  '<h2 style="margin:0 0 4px 0;font-size:1.05rem">Wi-Fi сети станции</h2>' +
                  '<p class="hint" style="margin:0">Поиск сетей 2.4 / 5 ГГц и ввод пароля напрямую со смартфона по Bluetooth или Wi-Fi.</p>' +
                '</div>' +
                '<button type="button" class="btn btn-accent" id="osmOpenWifiBtn">Настроить Wi-Fi</button>' +
              '</div>';
            sysSec.insertBefore(card, sysSec.firstChild);
            var btn = document.getElementById('osmOpenWifiBtn');
            if (btn) {
              btn.addEventListener('click', function () {
                nativeBridge.openWifiSetup();
              });
            }
          }

          if (document.readyState === 'loading') {
            document.addEventListener('DOMContentLoaded', injectWifiCardIfMissing);
          } else {
            injectWifiCardIfMissing();
          }
          setInterval(injectWifiCardIfMissing, 2500);
        })();
    """.trimIndent()
}
