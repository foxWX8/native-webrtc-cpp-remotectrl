// JSON-RPC 2.0 WebView2 Bridge Client
class RpcClient {
    constructor() {
        this._nextId = 1;
        this._pending = new Map();
        this._listeners = new Map();

        if (window.chrome && window.chrome.webview) {
            window.chrome.webview.addEventListener('message', (event) => {
                let msg = event.data;
                if (typeof msg === 'string') {
                    try {
                        msg = JSON.parse(msg);
                    } catch {
                        return;
                    }
                }
                if (!msg || typeof msg !== 'object') return;

                if (Object.prototype.hasOwnProperty.call(msg, 'id') && msg.id !== null) {
                    const entry = this._pending.get(msg.id);
                    if (entry) {
                        this._pending.delete(msg.id);
                        if (msg.error) {
                            entry.reject(new Error(msg.error.message || 'RPC 调用失败'));
                        } else {
                            entry.resolve(msg.result);
                        }
                    }
                    return;
                }

                if (msg.method) {
                    const handlers = this._listeners.get(msg.method);
                    if (handlers) {
                        for (const fn of handlers) {
                            fn(msg.params || {});
                        }
                    }
                }
            });
        }
    }

    call(method, params = {}) {
        const id = this._nextId++;
        const payload = { jsonrpc: '2.0', id, method, params };
        return new Promise((resolve, reject) => {
            this._pending.set(id, { resolve, reject });
            if (window.chrome && window.chrome.webview) {
                window.chrome.webview.postMessage(payload);
            } else {
                this._pending.delete(id);
                resolve({});
            }
        });
    }

    notify(method, params = {}) {
        if (window.chrome && window.chrome.webview) {
            window.chrome.webview.postMessage({ jsonrpc: '2.0', method, params });
        }
    }

    on(eventMethod, callback) {
        if (!this._listeners.has(eventMethod)) {
            this._listeners.set(eventMethod, new Set());
        }
        this._listeners.get(eventMethod).add(callback);
    }
}

export const rpc = new RpcClient();
