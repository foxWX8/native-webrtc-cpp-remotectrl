#pragma once

#include <string_view>

namespace remote::signaling {

// Self-contained Google Gemini-inspired WebRTC Browser Remote-Control Portal.
// Served directly by SignalingServer on GET /rc and GET /remote (zero external dependencies).
inline constexpr std::string_view kWebPortalHtml = R"HTML(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1.0,maximum-scale=1.0,user-scalable=no">
<title>RemoteCtrl Web · 浏览器远程桌面</title>
<style>
:root {
    --bg-canvas: #131314;
    --bg-surface: #1E1F20;
    --bg-surface-hover: #282A2C;
    --bg-elevated: #282A2C;
    --bg-capsule: rgba(30, 31, 32, 0.90);
    --text-primary: #E3E3E3;
    --text-secondary: #C4C7C5;
    --text-muted: #8E918F;
    --border-subtle: #333537;
    --accent-primary: #A8C7FA;
    --accent-on: #062E6F;
    --gemini-grad: linear-gradient(90deg, #4285F4 0%, #9B72CB 52%, #D96570 100%);
    --font-sans: 'Google Sans', 'Segoe UI', 'PingFang SC', 'Microsoft YaHei UI', system-ui, sans-serif;
    --font-mono: 'Cascadia Code', 'Consolas', monospace;
}
@media (prefers-color-scheme: light) {
    :root {
        --bg-canvas: #FFFFFF;
        --bg-surface: #F0F4F9;
        --bg-surface-hover: #E3E9F1;
        --bg-elevated: #FFFFFF;
        --bg-capsule: rgba(240, 244, 249, 0.92);
        --text-primary: #1F1F1F;
        --text-secondary: #444746;
        --text-muted: #747775;
        --border-subtle: #E1E3E1;
        --accent-primary: #0B57D0;
        --accent-on: #FFFFFF;
    }
}
* { box-sizing: border-box; margin: 0; padding: 0; }
html, body {
    width: 100%; height: 100%; overflow: hidden;
    background: var(--bg-canvas); color: var(--text-primary);
    font-family: var(--font-sans); font-size: 14px;
    -webkit-font-smoothing: antialiased; user-select: none;
}
.home-wrap {
    width: 100%; height: 100%; display: flex; flex-direction: column;
    align-items: center; justify-content: center; padding: 24px;
    position: relative; z-index: 20; background: var(--bg-canvas);
}
.home-wrap.hidden-view { display: none; }
.hero-box { max-width: 640px; width: 100%; display: flex; flex-direction: column; gap: 22px; }
.brand-row { display: inline-flex; align-items: center; gap: 8px; font-weight: 600; font-size: 15px; color: var(--text-secondary); }
.grad-title {
    font-size: 38px; font-weight: 600; letter-spacing: -0.02em; line-height: 1.2;
    background: var(--gemini-grad); -webkit-background-clip: text; background-clip: text; color: transparent;
    width: fit-content;
}
.sub-desc { font-size: 16px; color: var(--text-muted); }
.prompt-card {
    background: var(--bg-surface); border-radius: 28px; padding: 18px 20px;
    border: 1px solid var(--border-subtle); display: flex; flex-direction: column; gap: 14px;
    box-shadow: 0 8px 28px rgba(0,0,0,0.12);
}
.input-row { display: flex; gap: 10px; flex-wrap: wrap; }
.text-in {
    flex: 1; min-width: 180px; height: 42px; padding: 0 14px; border-radius: 14px;
    border: 1px solid var(--border-subtle); background: var(--bg-canvas);
    color: var(--text-primary); font-size: 15px; outline: none;
}
.text-in:focus { border-color: var(--accent-primary); }
.primary-btn {
    height: 42px; padding: 0 22px; border-radius: 999px; border: none;
    background: var(--accent-primary); color: var(--accent-on);
    font-weight: 600; font-size: 14px; cursor: pointer; white-space: nowrap;
}
.status-line { font-size: 13px; color: var(--text-muted); display: flex; align-items: center; justify-content: space-between; gap: 8px; }
.shimmer {
    height: 4px; width: 100%; border-radius: 999px; background: var(--gemini-grad);
    background-size: 200% 100%; animation: pulse 1.6s linear infinite; display: none;
}
@keyframes pulse { 0% { background-position: 0% 50%; } 100% { background-position: 200% 50%; } }

/* Remote Video Stage (kept rendered underneath so <video> decodes first frame cleanly before reveal!) */
#stage-wrap {
    position: fixed; inset: 0; background: #0B0C0E;
    display: flex; align-items: center; justify-content: center;
    visibility: hidden; opacity: 0; pointer-events: none;
    transition: opacity 0.18s ease; z-index: 10;
}
#stage-wrap.active {
    visibility: visible; opacity: 1; pointer-events: auto; z-index: 25;
}
#remote-video {
    width: 100%; height: 100%; object-fit: contain; outline: none; cursor: default;
}
#remote-video.fill { object-fit: fill; }

/* Reconnecting Banner */
.reconnect-pill {
    position: fixed; top: 16px; left: 50%; transform: translateX(-50%);
    padding: 6px 16px; border-radius: 999px;
    background: rgba(176, 96, 0, 0.90); color: #FFF; font-size: 12.5px; font-weight: 500;
    z-index: 55; display: none;
}
.reconnect-pill.show { display: block; }
.route-notice-pill {
    position: fixed; top: 22px; left: 50%; transform: translateX(-50%) translateY(-8px);
    padding: 8px 18px; border-radius: 999px;
    background: rgba(176, 96, 0, 0.88); color: #FFF;
    border: 1px solid rgba(255, 214, 102, 0.35); backdrop-filter: blur(12px);
    font-size: 13px; font-weight: 500; white-space: nowrap;
    pointer-events: none; z-index: 52; opacity: 0;
    transition: opacity 0.35s ease, transform 0.35s ease;
}
.route-notice-pill.show { opacity: 1; transform: translateX(-50%) translateY(0); }

/* Floating Capsule */
.capsule {
    position: fixed; bottom: 20px; left: 50%; transform: translateX(-50%);
    width: max-content; max-width: calc(100% - 24px);
    padding: 7px 12px 7px 16px; border-radius: 26px;
    background: var(--bg-capsule); backdrop-filter: blur(18px);
    border: 1px solid var(--border-subtle); box-shadow: 0 12px 36px rgba(0,0,0,0.45);
    display: flex; flex-wrap: wrap; align-items: center; justify-content: center; gap: 8px;
    z-index: 30; transition: opacity 0.22s ease, transform 0.22s ease;
}
.capsule.hidden { opacity: 0; transform: translateX(-50%) translateY(14px); pointer-events: none; }
.stat-text { font-family: var(--font-mono); font-size: 12px; padding-right: 8px; border-right: 1px solid var(--border-subtle); white-space: nowrap; }
.pill-sel, .pill-btn {
    height: 32px; padding: 0 12px; border-radius: 999px; border: 1px solid var(--border-subtle);
    background: var(--bg-canvas); color: var(--text-primary); font-size: 12px; font-weight: 500;
    line-height: 1; white-space: nowrap; flex-shrink: 0; cursor: pointer; display: inline-flex; align-items: center; justify-content: center;
}
.danger-btn {
    height: 32px; padding: 0 15px; border-radius: 999px; border: none;
    background: #B3261E; color: #FFF; font-size: 12.5px; font-weight: 600;
    line-height: 1; white-space: nowrap; flex-shrink: 0; cursor: pointer;
}

/* Collab Drawer */
.drawer {
    position: fixed; top: 16px; right: 16px; bottom: 82px; width: 320px; max-width: calc(100% - 32px);
    background: var(--bg-elevated); border: 1px solid var(--border-subtle); border-radius: 22px;
    box-shadow: 0 16px 40px rgba(0,0,0,0.5); display: none; flex-direction: column; overflow: hidden; z-index: 40;
}
.drawer.open { display: flex; }
.msg-list { flex: 1; overflow-y: auto; padding: 12px; display: flex; flex-direction: column; gap: 8px; }
.bubble { padding: 8px 12px; border-radius: 14px; background: var(--bg-surface); max-width: 85%; font-size: 13px; word-break: break-word; align-self: flex-start; }
.bubble.self { background: var(--accent-primary); color: var(--accent-on); align-self: flex-end; }
.toast {
    position: fixed; top: 18px; left: 50%; transform: translateX(-50%);
    padding: 8px 16px; border-radius: 999px; background: var(--bg-elevated);
    border: 1px solid var(--border-subtle); font-size: 13px; z-index: 60; display: none;
}
.toast.show { display: block; }
.icp-footer {
    position: absolute; bottom: 16px; left: 0; right: 0;
    text-align: center; font-size: 12px; color: var(--text-muted);
    padding: 0 16px;
}
.icp-footer a { color: inherit; text-decoration: none; transition: color 0.15s ease; }
.icp-footer a:hover { color: var(--text-secondary); text-decoration: underline; }
</style>
</head>
<body>
<div id="home-view" class="home-wrap">
    <div class="hero-box">
        <div class="brand-row">
            <svg width="20" height="20" viewBox="0 0 24 24"><path d="M12 2C12 7.52 16.48 12 22 12C16.48 12 12 16.48 12 22C12 16.48 7.52 12 2 12C7.52 12 12 7.52 12 2Z" fill="#7B88F8"/></svg>
            <span>RemoteCtrl Web 免安装远控台</span>
        </div>
        <div>
            <h1 class="grad-title">浏览器即刻远程控制</h1>
            <p class="sub-desc" style="margin-top:6px;">无需下载客户端，通过加密 WebRTC 通道直连远端 Windows 桌面</p>
        </div>
        <form id="connect-form" class="prompt-card" autocomplete="off">
            <div id="shimmer-bar" class="shimmer"></div>
            <div class="input-row">
                <input id="peer-input" class="text-in" type="text" placeholder="输入目标设备 ID（如 BC2-B8A-BF1）" required />
                <input id="key-input" class="text-in" type="password" style="max-width:190px;" placeholder="访问口令（可选）" />
                <button id="connect-btn" class="primary-btn" type="submit">立即连接</button>
            </div>
            <div class="status-line">
                <span id="sig-status">正在初始化信令通道...</span>
                <button type="button" id="btn-cancel-wait" class="pill-btn" style="display:none;height:26px;">取消呼叫</button>
            </div>
        </form>
    </div>
    <footer class="icp-footer">
        <a href="https://beian.miit.gov.cn/" target="_blank" rel="noopener noreferrer">鄂ICP备2026073650号</a>
    </footer>
</div>

<div id="reconnect-banner" class="reconnect-pill">网络波动，正在自动恢复画面连接...</div>
<div id="route-notice-pill" class="route-notice-pill"></div>

<div id="stage-wrap">
    <!-- muted is REQUIRED on initial load so Chrome/Edge/Safari allow zero-gesture autoplay! -->
    <video id="remote-video" muted autoplay playsinline tabindex="0"></video>
    <audio id="remote-audio" autoplay></audio>

    <div id="hud-capsule" class="capsule">
        <span id="stat-badge" class="stat-text">准备画面...</span>
        <select id="sel-display" class="pill-sel" style="display:none;"></select>
        <select id="sel-quality" class="pill-sel">
            <option value="720p30">720p 30fps</option>
            <option value="720p60">720p 60fps</option>
            <option value="1080p30">1080p 30fps</option>
            <option value="1080p60">1080p 60fps</option>
            <option value="2k30" selected>2K 30fps</option>
            <option value="2k60">2K 60fps</option>
            <option value="4k30">4K 30fps</option>
        </select>
        <button type="button" id="btn-audio" class="pill-btn" title="开启或静音远端电脑声音">声音: 关</button>
        <button type="button" id="btn-mic" class="pill-btn" title="开启本机麦克风与远端双向语音对话">麦克风: 关</button>
        <button type="button" id="btn-scale" class="pill-btn">等比</button>
        <button type="button" id="btn-collab" class="pill-btn">聊天/文件</button>
        <button type="button" id="btn-fs" class="pill-btn">全屏</button>
        <button type="button" id="btn-hangup" class="danger-btn">结束</button>
    </div>

    <aside id="collab-drawer" class="drawer">
        <div style="padding:12px 14px;border-bottom:1px solid var(--border-subtle);display:flex;justify-content:space-between;align-items:center;">
            <div>
                <div style="font-weight:600;font-size:13.5px;">聊天与文件快传</div>
                <div id="file-stat" style="font-size:11px;color:var(--text-muted);">支持 50 MB 以内文件互传</div>
            </div>
            <button type="button" id="btn-close-drawer" class="pill-btn" style="padding:0 9px;">✕</button>
        </div>
        <div id="chat-box" class="msg-list"></div>
        <div style="padding:8px 12px;border-top:1px solid var(--border-subtle);display:flex;gap:6px;">
            <input type="file" id="file-picker" style="display:none;" />
            <button type="button" id="btn-send-clip" class="pill-btn" title="发送剪贴板文本至远端">贴文本</button>
            <button type="button" id="btn-pick-file" class="pill-btn">传文件</button>
            <input id="chat-in" class="text-in" style="height:32px;font-size:13px;min-width:0;" placeholder="发消息..." />
            <button type="button" id="btn-send-chat" class="primary-btn" style="height:32px;padding:0 12px;font-size:12px;">发送</button>
        </div>
    </aside>
</div>

<div id="toast" class="toast"></div>

<script>
(() => {
    const $ = id => document.getElementById(id);
    const myId = 'web-' + Math.random().toString(36).slice(2, 8);

    let ws = null, wsReady = false, pingTimer = null;
    let autoConnectPending = false, connectingInProgress = false;
    let pc = null, ctlCh = null, rtCh = null, fileCh = null, audioCh = null;
    let audioCtx = null, nextAudioTime = 0;
    let remoteDescReady = false, pendingIceCandidates = [];
    let sigChain = Promise.resolve();

    let sessionId = '', targetPeer = '', activeInviteId = '';
    let ctlSeq = 0, rtSeq = 0;
    let displayRev = 0, inputAllowed = true, stretch = false, audioEnabled = false, userMutedAudio = false;
    let micStream = null, micSender = null;
    let remoteAudioStream = null;
    let hudTimer = null, statsTimer = null, iceRecoverTimer = null, firstFrameFallbackTimer = null, routeNoticeTimer = null;
    let lastRouteMode = '';
    let lastBytes = 0, lastTs = 0;
    const incomingFiles = new Map();

    // DOM KeyboardEvent.code -> [winScanCode, winVirtualKey, extended]
    const KEY_MAP = {
        Escape:[0x01,0x1B,0], Digit1:[0x02,0x31,0], Digit2:[0x03,0x32,0], Digit3:[0x04,0x33,0],
        Digit4:[0x05,0x34,0], Digit5:[0x06,0x35,0], Digit6:[0x07,0x36,0], Digit7:[0x08,0x37,0],
        Digit8:[0x09,0x38,0], Digit9:[0x0A,0x39,0], Digit0:[0x0B,0x30,0], Minus:[0x0C,0xBD,0],
        Equal:[0x0D,0xBB,0], Backspace:[0x0E,0x08,0], Tab:[0x0F,0x09,0],
        KeyQ:[0x10,0x51,0], KeyW:[0x11,0x57,0], KeyE:[0x12,0x45,0], KeyR:[0x13,0x52,0],
        KeyT:[0x14,0x54,0], KeyY:[0x15,0x59,0], KeyU:[0x16,0x55,0], KeyI:[0x17,0x49,0],
        KeyO:[0x18,0x4F,0], KeyP:[0x19,0x50,0], BracketLeft:[0x1A,0xDB,0], BracketRight:[0x1B,0xDD,0],
        Enter:[0x1C,0x0D,0], ControlLeft:[0x1D,0xA2,0], ControlRight:[0x1D,0xA3,1],
        KeyA:[0x1E,0x41,0], KeyS:[0x1F,0x53,0], KeyD:[0x20,0x44,0], KeyF:[0x21,0x46,0],
        KeyG:[0x22,0x47,0], KeyH:[0x23,0x48,0], KeyJ:[0x24,0x4A,0], KeyK:[0x25,0x4B,0],
        KeyL:[0x26,0x4C,0], Semicolon:[0x27,0xBA,0], Quote:[0x28,0xDE,0], Backquote:[0x29,0xC0,0],
        ShiftLeft:[0x2A,0xA0,0], Backslash:[0x2B,0xDC,0],
        KeyZ:[0x2C,0x5A,0], KeyX:[0x2D,0x58,0], KeyC:[0x2E,0x43,0], KeyV:[0x2F,0x56,0],
        KeyB:[0x30,0x42,0], KeyN:[0x31,0x4E,0], KeyM:[0x32,0x4D,0], Comma:[0x33,0xBC,0],
        Period:[0x34,0xBE,0], Slash:[0x35,0xBF,0], ShiftRight:[0x36,0xA1,0],
        AltLeft:[0x38,0xA4,0], AltRight:[0x38,0xA5,1], Space:[0x39,0x20,0], CapsLock:[0x3A,0x14,0],
        F1:[0x3B,0x70,0], F2:[0x3C,0x71,0], F3:[0x3D,0x72,0], F4:[0x3E,0x73,0],
        F5:[0x3F,0x74,0], F6:[0x40,0x75,0], F7:[0x41,0x76,0], F8:[0x42,0x77,0],
        F9:[0x43,0x78,0], F10:[0x44,0x79,0], F11:[0x57,0x7A,0], F12:[0x58,0x7B,0],
        Home:[0x47,0x24,1], ArrowUp:[0x48,0x26,1], PageUp:[0x49,0x21,1],
        ArrowLeft:[0x4B,0x25,1], ArrowRight:[0x4D,0x27,1], End:[0x4F,0x23,1],
        ArrowDown:[0x50,0x28,1], PageDown:[0x51,0x22,1], Insert:[0x52,0x2D,1], Delete:[0x53,0x2E,1],
        MetaLeft:[0x5B,0x5B,1], MetaRight:[0x5C,0x5C,1]
    };

    function toast(msg) {
        const t = $('toast');
        t.textContent = msg;
        t.classList.add('show');
        clearTimeout(t._tm);
        t._tm = setTimeout(() => t.classList.remove('show'), 2800);
    }

    function uuid4() {
        return 'xxxxxxxx-xxxx-4xxx-yxxx-xxxxxxxxxxxx'.replace(/[xy]/g, c => {
            const r = Math.random() * 16 | 0;
            return (c === 'x' ? r : (r & 0x3 | 0x8)).toString(16);
        });
    }

    function parseUrlParams() {
        const raw = (location.hash.startsWith('#') ? location.hash.slice(1) : location.search.slice(1));
        const p = new URLSearchParams(raw);
        if (p.get('id')) $('peer-input').value = p.get('id');
        if (p.get('key')) $('key-input').value = p.get('key');
        if (p.get('id')) autoConnectPending = true;
    }

    function candidateWsUrls() {
        const proto = location.protocol === 'https:' ? 'wss:' : 'ws:';
        const urls = [];
        if (location.port && location.port !== '80' && location.port !== '443') {
            urls.push(`${proto}//${location.host}/ws`);
        } else {
            urls.push(`${proto}//${location.host}/rc-ws`);
            if (location.protocol === 'http:') {
                urls.push(`ws://${location.hostname}:8001/ws`);
            }
        }
        return urls;
    }

    function connectSignaling(urlIdx = 0) {
        clearInterval(pingTimer);
        const urls = candidateWsUrls();
        const url = urls[urlIdx % urls.length];
        if (!pc) $('sig-status').textContent = `正在连接信令 ${url}...`;

        ws = new WebSocket(url);
        let opened = false;

        ws.onopen = () => {
            opened = true;
            ws.send(JSON.stringify({ v: 2, type: 'register', userId: myId, deviceName: 'Web 浏览器端', proto: 2 }));
            // Send application-level heartbeat every 15s so SignalingServer never drops idle sessions at 45s!
            pingTimer = setInterval(() => {
                sendSig({ v: 2, type: 'ping', timestamp: Date.now() });
            }, 15000);
        };
        ws.onmessage = ev => {
            let m;
            try { m = JSON.parse(ev.data); } catch { return; }
            // Serialize signaling processing strictly in order so ICE never races ahead of setRemoteDescription!
            sigChain = sigChain.then(() => handleSignaling(m)).catch(() => {});
        };
        ws.onerror = () => {};
        ws.onclose = () => {
            wsReady = false;
            clearInterval(pingTimer);
            if (!opened && urlIdx + 1 < urls.length) {
                connectSignaling(urlIdx + 1);
                return;
            }
            if (!pc) {
                $('sig-status').textContent = '信令已断开，2 秒后自动重连...';
            }
            setTimeout(() => connectSignaling(0), 2000);
        };
    }

    function sendSig(obj) {
        if (ws && ws.readyState === WebSocket.OPEN) {
            ws.send(JSON.stringify(obj));
            return true;
        }
        return false;
    }

    function startInvite() {
        const peer = $('peer-input').value.trim();
        if (!peer) return;
        if (!wsReady) {
            autoConnectPending = true;
            toast('正在等待信令就绪...');
            return;
        }
        if (connectingInProgress) return;
        connectingInProgress = true;
        targetPeer = peer;
        activeInviteId = uuid4();
        $('shimmer-bar').style.display = 'block';
        $('connect-btn').disabled = true;
        $('btn-cancel-wait').style.display = 'inline-flex';
        $('sig-status').textContent = `正在连接 ${peer}，正在建立加密画面流...`;
        sendSig({
            v: 2,
            type: 'session.invite',
            toUserId: peer,
            inviteId: activeInviteId,
            controllerName: '浏览器网页远控',
            accessKey: $('key-input').value.trim(),
            permissions: { screen: true, input: true, clipboard: true, file: true }
        });
    }

    function resetLoadingUi(statusMsg) {
        connectingInProgress = false;
        $('shimmer-bar').style.display = 'none';
        $('connect-btn').disabled = false;
        $('btn-cancel-wait').style.display = 'none';
        if (statusMsg) $('sig-status').textContent = statusMsg;
    }

    async function flushPendingIce() {
        if (!pc || !remoteDescReady) return;
        const batch = pendingIceCandidates.splice(0, pendingIceCandidates.length);
        for (const c of batch) {
            try { await pc.addIceCandidate(c); } catch {}
        }
    }

    async function handleSignaling(m) {
        if (m.type === 'pong') return;

        if (m.type === 'registered') {
            wsReady = true;
            if (!pc && !connectingInProgress) {
                $('sig-status').textContent = `信令在线 (${myId}) · 输入设备 ID 即可发起远控`;
            }
            if (autoConnectPending) {
                autoConnectPending = false;
                startInvite();
            }
            return;
        }
        if (m.type === 'error') {
            const msg = m.detail || m.code || '请求失败';
            if (!pc) resetLoadingUi(`连接未建立: ${msg}`);
            toast(msg);
            return;
        }
        if (m.type === 'session.reject') {
            const r = m.reason || '对方拒绝了连接请求';
            resetLoadingUi(`连接被拒绝: ${r}`);
            toast(r);
            return;
        }
        if (m.type === 'session.accepted') {
            sessionId = m.sessionId || '';
            targetPeer = m.peerId || targetPeer;
            $('sig-status').textContent = '对方已接受，正在解码远端桌面画面...';
            const iceServers = Array.isArray(m.iceServers) && m.iceServers.length > 0
                ? m.iceServers
                : [{ urls: 'stun:stun.l.google.com:19302' }];
            await startWebRtc(iceServers);
            return;
        }
        if (m.type === 'session.end' || m.type === 'hangup') {
            if (m.sessionId && sessionId && m.sessionId !== sessionId) return;
            // Ignore transient signaling-only disconnect if P2P media & control channel are healthy
            if (m.reason === 'peer_disconnected'
                && pc && (pc.iceConnectionState === 'connected' || pc.iceConnectionState === 'completed')
                && ctlCh && ctlCh.readyState === 'open') {
                return;
            }
            teardownSession('远端已结束本次远程协助');
            return;
        }
        if (!pc) return;

        if (m.type === 'webrtc.answer' || m.type === 'answer') {
            remoteDescReady = false;
            await pc.setRemoteDescription({ type: 'answer', sdp: m.sdp });
            remoteDescReady = true;
            await flushPendingIce();
        } else if (m.type === 'webrtc.offer' || m.type === 'offer') {
            remoteDescReady = false;
            await pc.setRemoteDescription({ type: 'offer', sdp: m.sdp });
            remoteDescReady = true;
            await flushPendingIce();
            const ans = await pc.createAnswer();
            await pc.setLocalDescription(ans);
            sendSig({ v: 2, type: 'webrtc.answer', toUserId: targetPeer, sessionId, sdp: ans.sdp });
        } else if (m.type === 'webrtc.ice' || m.type === 'ice-candidate') {
            if (!m.candidate) return;
            const candObj = {
                sdpMid: m.mid ?? m.sdpMid ?? '0',
                sdpMLineIndex: m.mlineIndex ?? m.sdpMLineIndex ?? 0,
                candidate: m.candidate
            };
            if (!remoteDescReady || !pc.remoteDescription) {
                pendingIceCandidates.push(candObj);
            } else {
                try { await pc.addIceCandidate(candObj); } catch {}
            }
        }
    }

    function revealVideoStage() {
        clearTimeout(firstFrameFallbackTimer);
        connectingInProgress = false;
        $('connect-btn').disabled = false;
        $('btn-cancel-wait').style.display = 'none';
        $('shimmer-bar').style.display = 'none';
        $('home-view').classList.add('hidden-view');
        $('stage-wrap').classList.add('active');
        const v = $('remote-video');
        v.muted = true; // Video element stays muted; separate <audio> plays sound when user unmutes!
        v.play().catch(() => {});
        v.focus();
        wakeHud();
    }

    async function triggerIceRecovery() {
        if (!pc || !wsReady || !targetPeer || !sessionId) return;
        try {
            pc.restartIce();
            const offer = await pc.createOffer({ iceRestart: true });
            await pc.setLocalDescription(offer);
            sendSig({ v: 2, type: 'webrtc.offer', toUserId: targetPeer, sessionId, sdp: offer.sdp });
        } catch {}
    }

    async function startWebRtc(iceServers) {
        teardownPeerOnly();
        ctlSeq = 0; rtSeq = 0;
        remoteDescReady = false;
        pendingIceCandidates = [];

        pc = new RTCPeerConnection({ iceServers, iceCandidatePoolSize: 2 });

        const videoTrans = pc.addTransceiver('video', { direction: 'recvonly' });
        if (typeof RTCRtpReceiver !== 'undefined' && RTCRtpReceiver.getCapabilities && videoTrans.setCodecPreferences) {
            try {
                const caps = RTCRtpReceiver.getCapabilities('video');
                if (caps && Array.isArray(caps.codecs)) {
                    const rank = c => {
                        const m = (c.mimeType || '').toLowerCase();
                        if (m === 'video/h265' || m === 'video/hevc') return 0;
                        if (m === 'video/h264') return 1;
                        return 2;
                    };
                    const sorted = [...caps.codecs].sort((a, b) => rank(a) - rank(b));
                    videoTrans.setCodecPreferences(sorted);
                }
            } catch {}
        }
        pc.addTransceiver('audio', { direction: 'recvonly' });

        ctlCh = pc.createDataChannel('ctl', { ordered: true });
        rtCh = pc.createDataChannel('rt', { ordered: false, maxRetransmits: 0 });
        fileCh = pc.createDataChannel('file', { ordered: true });
        fileCh.binaryType = 'arraybuffer';
        audioCh = pc.createDataChannel('audio', { ordered: false, maxRetransmits: 0 });
        audioCh.binaryType = 'arraybuffer';
        audioCh.onmessage = ev => handleIncomingSystemAudio(ev.data);

        ctlCh.onopen = () => {
            sendCtl('video.request_frame', {});
            setTimeout(() => {
                if (pc && $('remote-video').videoWidth === 0) sendCtl('video.request_frame', {});
            }, 400);
            setTimeout(() => {
                if (pc && $('remote-video').videoWidth === 0) sendCtl('video.request_frame', {});
            }, 1000);
        };
        ctlCh.onmessage = ev => handleControlJson(ev.data);
        rtCh.binaryType = 'arraybuffer';
        const CURSOR_CSS = ['default','text','pointer','wait','progress','crosshair','ew-resize','ns-resize','nwse-resize','nesw-resize','move','not-allowed','help'];
        rtCh.onmessage = ev => {
            if (ev.data instanceof ArrayBuffer && ev.data.byteLength >= 2) {
                const u8 = new Uint8Array(ev.data);
                if (u8[0] === 0xB3) {
                    const s = u8[1];
                    $('remote-video').style.cursor = (s === 255) ? 'none' : (CURSOR_CSS[s] || 'default');
                }
            }
        };
        fileCh.onmessage = ev => handleIncomingFilePacket(ev.data);

        const v = $('remote-video');
        const aud = $('remote-audio');

        pc.ontrack = ev => {
            if (ev.track.kind === 'video') {
                // Dedicated single-track MediaStream on muted <video> guarantees zero-gesture autoplay!
                const videoStream = new MediaStream([ev.track]);
                v.muted = true;
                v.srcObject = videoStream;

                const onFrameReady = () => {
                    if (v.videoWidth > 0) {
                        v.removeEventListener('loadeddata', onFrameReady);
                        v.removeEventListener('resize', onFrameReady);
                        revealVideoStage();
                    }
                };
                v.addEventListener('loadeddata', onFrameReady);
                v.addEventListener('resize', onFrameReady);
                v.play().then(() => {
                    if (v.videoWidth > 0) revealVideoStage();
                }).catch(() => {});

                // Safety fallback: reveal stage within 1.5s even if desktop is static
                clearTimeout(firstFrameFallbackTimer);
                firstFrameFallbackTimer = setTimeout(() => {
                    if (pc) revealVideoStage();
                }, 1500);
            } else if (ev.track.kind === 'audio') {
                if (!remoteAudioStream) remoteAudioStream = new MediaStream();
                if (!remoteAudioStream.getTrackById(ev.track.id)) {
                    remoteAudioStream.addTrack(ev.track);
                }
                aud.srcObject = remoteAudioStream;
                aud.muted = !audioEnabled;
                if (audioEnabled) aud.play().catch(() => {});
            }
        };

        pc.onicecandidate = ev => {
            if (ev.candidate) {
                sendSig({
                    v: 2, type: 'webrtc.ice', toUserId: targetPeer, sessionId,
                    mid: ev.candidate.sdpMid || '0',
                    mlineIndex: ev.candidate.sdpMLineIndex || 0,
                    candidate: ev.candidate.candidate
                });
            }
        };

        pc.oniceconnectionstatechange = () => {
            if (!pc) return;
            const st = pc.iceConnectionState;
            if (st === 'connected' || st === 'completed') {
                clearTimeout(iceRecoverTimer);
                $('reconnect-banner').classList.remove('show');
            } else if (st === 'disconnected') {
                $('reconnect-banner').classList.add('show');
                triggerIceRecovery();
                clearTimeout(iceRecoverTimer);
                iceRecoverTimer = setTimeout(() => {
                    if (pc && pc.iceConnectionState === 'disconnected') {
                        teardownSession('网络中断超过 15 秒，连接已断开');
                    }
                }, 15000);
            } else if (st === 'failed') {
                triggerIceRecovery();
            }
        };

        const offer = await pc.createOffer();
        await pc.setLocalDescription(offer);
        sendSig({ v: 2, type: 'webrtc.offer', toUserId: targetPeer, sessionId, sdp: offer.sdp });

        clearInterval(statsTimer);
        statsTimer = setInterval(pollStats, 1000);
    }

    function sendCtl(type, payload) {
        if (ctlCh && ctlCh.readyState === 'open') {
            ctlCh.send(JSON.stringify({ v: 2, type, sessionId, seq: ++ctlSeq, ts: Date.now(), payload }));
            return true;
        }
        return false;
    }

    function sendRt(type, payload) {
        if (rtCh && rtCh.readyState === 'open') {
            rtCh.send(JSON.stringify({ v: 2, type, sessionId, seq: ++rtSeq, ts: Date.now(), payload }));
            return true;
        }
        return false;
    }

    function handleControlJson(raw) {
        let env;
        try { env = JSON.parse(raw); } catch { return; }
        const p = env.payload || {};
        if (env.type === 'session.bye') {
            teardownSession('远端已结束本次远程协助');
            return;
        }
        if (env.type === 'control.ready') {
            if ($('remote-video').videoWidth === 0) sendCtl('video.request_frame', {});
            displayRev = p.displayRevision || 0;
            inputAllowed = !!(p.permissions ? p.permissions.input : true);
            if (p.qualityPreset) $('sel-quality').value = p.qualityPreset;
            const cnt = p.displayCount || 1;
            const sel = $('sel-display');
            if (cnt > 1) {
                sel.innerHTML = '';
                for (let i = 0; i < cnt; i++) {
                    const o = document.createElement('option');
                    o.value = i; o.textContent = `屏幕 ${i + 1}`;
                    sel.appendChild(o);
                }
                sel.value = p.selectedDisplay || 0;
                sel.style.display = 'inline-flex';
            } else {
                sel.style.display = 'none';
            }
        } else if (env.type === 'quality.applied' && p.preset) {
            $('sel-quality').value = p.preset;
            toast(`远端画质与帧率已切换为 ${p.preset.toUpperCase()}`);
        } else if (env.type === 'chat.text' && p.text) {
            appendChat(p.text, false);
        } else if (env.type === 'clipboard.text' && p.text) {
            navigator.clipboard?.writeText(p.text).catch(() => {});
        }
    }

    function mapVideoNormalized(clientX, clientY) {
        const v = $('remote-video');
        const rect = v.getBoundingClientRect();
        if (rect.width <= 0 || rect.height <= 0) return null;
        let rx = rect.left, ry = rect.top, rw = rect.width, rh = rect.height;
        if (!stretch && v.videoWidth > 0 && v.videoHeight > 0) {
            const scale = Math.min(rect.width / v.videoWidth, rect.height / v.videoHeight);
            rw = v.videoWidth * scale;
            rh = v.videoHeight * scale;
            rx = rect.left + (rect.width - rw) * 0.5;
            ry = rect.top + (rect.height - rh) * 0.5;
        }
        const nx = Math.max(0, Math.min(1, (clientX - rx) / rw));
        const ny = Math.max(0, Math.min(1, (clientY - ry) / rh));
        return { nx, ny };
    }

    function bindVideoInput() {
        const v = $('remote-video');
        let lastMoveTs = 0;
        const sendBinMove = (nx, ny) => {
            if (!rtCh || rtCh.readyState !== 'open' || rtCh.bufferedAmount > 262144) return;
            const buf = new ArrayBuffer(9);
            const dv = new DataView(buf);
            dv.setUint8(0, 0xB1);
            dv.setFloat32(1, nx, true);
            dv.setFloat32(5, ny, true);
            rtCh.send(buf);
        };
        const sendBinWheel = (dx, dy) => {
            if (!rtCh || rtCh.readyState !== 'open' || rtCh.bufferedAmount > 262144) return;
            const buf = new ArrayBuffer(5);
            const dv = new DataView(buf);
            dv.setUint8(0, 0xB2);
            dv.setInt16(1, Math.max(-32768, Math.min(32767, dx)), true);
            dv.setInt16(3, Math.max(-32768, Math.min(32767, dy)), true);
            rtCh.send(buf);
        };
        v.addEventListener('contextmenu', e => e.preventDefault());
        v.addEventListener('mousemove', e => {
            const now = performance.now();
            if (e.clientY > window.innerHeight - 96 || e.clientY < 64) wakeHud();
            if (!inputAllowed || now - lastMoveTs < 8) return;
            lastMoveTs = now;
            const pt = mapVideoNormalized(e.clientX, e.clientY);
            if (pt) sendBinMove(pt.nx, pt.ny);
        });
        const btnName = b => (b === 2 ? 'right' : (b === 1 ? 'middle' : 'left'));
        v.addEventListener('mousedown', e => {
            v.focus();
            if (v.paused) v.play().catch(() => {});
            // Auto-unmute remote system audio on first click on the desktop (browser user gesture unlocked!)
            if (!audioEnabled && !userMutedAudio) {
                audioEnabled = true;
                const aud = $('remote-audio');
                aud.muted = false;
                aud.play().catch(() => {});
                $('btn-audio').textContent = '声音: 开';
            }
            if (!inputAllowed) return;
            e.preventDefault();
            const pt = mapVideoNormalized(e.clientX, e.clientY);
            if (pt) sendCtl('input.pointer_button', { button: btnName(e.button), down: true, nx: pt.nx, ny: pt.ny, displayRevision: displayRev });
        });
        window.addEventListener('mouseup', e => {
            if (!$('stage-wrap').classList.contains('active') || !inputAllowed) return;
            if (e.target !== v) return;
            const pt = mapVideoNormalized(e.clientX, e.clientY);
            if (pt) sendCtl('input.pointer_button', { button: btnName(e.button), down: false, nx: pt.nx, ny: pt.ny, displayRevision: displayRev });
        });
        v.addEventListener('wheel', e => {
            if (!inputAllowed) return;
            e.preventDefault();
            const dy = e.deltaY === 0 ? 0 : (e.deltaY > 0 ? -120 : 120);
            const dx = e.deltaX === 0 ? 0 : (e.deltaX > 0 ? 120 : -120);
            sendBinWheel(dx, dy);
        }, { passive: false });

        const onKey = (e, down) => {
            if (!$('stage-wrap').classList.contains('active') || !inputAllowed) return;
            if (document.activeElement && document.activeElement.tagName === 'INPUT') return;
            const k = KEY_MAP[e.code];
            if (!k) return;
            e.preventDefault();
            sendCtl('input.key', { scanCode: k[0], virtualKey: k[1], extended: !!k[2], down });
        };
        window.addEventListener('keydown', e => onKey(e, true));
        window.addEventListener('keyup', e => onKey(e, false));
        window.addEventListener('blur', () => sendCtl('input.release_all', {}));
    }

    const ADPCM_IDX = [-1,-1,-1,-1,2,4,6,8,-1,-1,-1,-1,2,4,6,8];
    const ADPCM_STEP = [7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767];

    function handleIncomingSystemAudio(buf) {
        if (!audioEnabled || !(buf instanceof ArrayBuffer) || buf.byteLength < 14) return;
        const u8 = new Uint8Array(buf);
        if (u8[0] !== 0xA1) return;
        const chs = u8[1];
        if (chs !== 1 && chs !== 2) return;
        const dv = new DataView(buf);
        const rate = dv.getUint16(2, true) * 100;
        const frames = dv.getUint16(4, true);
        if (rate < 8000 || frames <= 0 || frames > 4096) return;

        if (!audioCtx) {
            const Ctx = window.AudioContext || window.webkitAudioContext;
            if (!Ctx) return;
            audioCtx = new Ctx();
            nextAudioTime = 0;
        }
        if (audioCtx.state === 'suspended') audioCtx.resume().catch(() => {});

        const pred = [dv.getInt16(6, true), dv.getInt16(10, true)];
        const stepIdx = [Math.min(88, u8[8]), Math.min(88, u8[12])];
        const ab = audioCtx.createBuffer(chs, frames, rate);
        const ch0 = ab.getChannelData(0);
        const ch1 = chs === 2 ? ab.getChannelData(1) : null;
        ch0[0] = pred[0] / 32768;
        if (ch1) ch1[0] = pred[1] / 32768;

        let nibIdx = 0;
        for (let f = 1; f < frames; f++) {
            for (let c = 0; c < chs; c++) {
                const b = u8[14 + (nibIdx >> 1)];
                const nib = (nibIdx & 1) === 0 ? (b & 0x0F) : ((b >> 4) & 0x0F);
                nibIdx++;
                const step = ADPCM_STEP[stepIdx[c]];
                let delta = step >> 3;
                if (nib & 4) delta += step;
                if (nib & 2) delta += step >> 1;
                if (nib & 1) delta += step >> 2;
                pred[c] = Math.max(-32768, Math.min(32767, pred[c] + ((nib & 8) ? -delta : delta)));
                stepIdx[c] = Math.max(0, Math.min(88, stepIdx[c] + ADPCM_IDX[nib]));
                if (c === 0) ch0[f] = pred[0] / 32768;
                else ch1[f] = pred[1] / 32768;
            }
        }
        const src = audioCtx.createBufferSource();
        src.buffer = ab;
        src.connect(audioCtx.destination);
        const now = audioCtx.currentTime;
        if (nextAudioTime < now || nextAudioTime > now + 0.18) nextAudioTime = now + 0.025;
        src.start(nextAudioTime);
        nextAudioTime += ab.duration;
    }

    // Binary File Transfer (1=META, 2=CHUNK, 3=END)
    function handleIncomingFilePacket(buf) {
        const u8 = new Uint8Array(buf);
        if (u8.length < 37) return;
        const pktType = u8[0];
        const id = new TextDecoder().decode(u8.subarray(1, 37));
        const dv = new DataView(buf);

        if (pktType === 1 && u8.length > 45) {
            const size = Number(dv.getBigUint64(37, true));
            const name = new TextDecoder().decode(u8.subarray(45));
            incomingFiles.set(id, { name, size, received: 0, parts: [] });
            $('file-stat').textContent = `正在接收: ${name} (0%)`;
        } else if (pktType === 2 && u8.length > 41) {
            const f = incomingFiles.get(id);
            if (!f) return;
            const chunk = u8.slice(41);
            f.parts.push(chunk);
            f.received += chunk.length;
            const pct = Math.min(100, Math.round(f.received * 100 / Math.max(1, f.size)));
            $('file-stat').textContent = `接收中 (${pct}%): ${f.name}`;
        } else if (pktType === 3) {
            const f = incomingFiles.get(id);
            if (!f) return;
            incomingFiles.delete(id);
            const blob = new Blob(f.parts);
            const a = document.createElement('a');
            a.href = URL.createObjectURL(blob);
            a.download = f.name;
            a.click();
            $('file-stat').textContent = `已下载文件: ${f.name}`;
            toast(`已接收文件: ${f.name}`);
        }
    }

    async function sendFileBinary(file) {
        if (!fileCh || fileCh.readyState !== 'open') { toast('文件通道未就绪'); return; }
        if (file.size === 0 || file.size > 50 * 1024 * 1024) { toast('请选择 50 MB 以内的文件'); return; }
        const idBytes = new TextEncoder().encode(uuid4());
        const nameBytes = new TextEncoder().encode(file.name);
        const bytes = new Uint8Array(await file.arrayBuffer());

        const meta = new ArrayBuffer(1 + 36 + 8 + nameBytes.length);
        const mu8 = new Uint8Array(meta);
        mu8[0] = 1; mu8.set(idBytes, 1);
        new DataView(meta).setBigUint64(37, BigInt(bytes.length), true);
        mu8.set(nameBytes, 45);
        fileCh.send(meta);

        const chunkSize = 16384;
        let idx = 0;
        for (let off = 0; off < bytes.length; off += chunkSize, idx++) {
            while (fileCh.bufferedAmount > 262144) {
                await new Promise(r => setTimeout(r, 15));
            }
            const slice = bytes.subarray(off, Math.min(bytes.length, off + chunkSize));
            const pkt = new ArrayBuffer(1 + 36 + 4 + slice.length);
            const pu8 = new Uint8Array(pkt);
            pu8[0] = 2; pu8.set(idBytes, 1);
            new DataView(pkt).setUint32(37, idx, true);
            pu8.set(slice, 41);
            fileCh.send(pkt);
            if (idx % 8 === 0) {
                $('file-stat').textContent = `发送中 (${Math.round(off * 100 / bytes.length)}%): ${file.name}`;
            }
        }
        const end = new ArrayBuffer(1 + 36 + 4);
        const eu8 = new Uint8Array(end);
        eu8[0] = 3; eu8.set(idBytes, 1);
        new DataView(end).setUint32(37, idx, true);
        fileCh.send(end);
        $('file-stat').textContent = `发送完成: ${file.name}`;
        toast(`文件已发送: ${file.name}`);
    }

    async function pollStats() {
        if (!pc) return;
        const reports = await pc.getStats();
        let rtt = -1, fps = -1, bytes = 0;
        let selectedPairId = '';
        const pairs = new Map();
        const cands = new Map();

        reports.forEach(r => {
            if (r.type === 'transport' && r.selectedCandidatePairId) {
                selectedPairId = r.selectedCandidatePairId;
            } else if (r.type === 'candidate-pair') {
                pairs.set(r.id, r);
            } else if (r.type === 'local-candidate' || r.type === 'remote-candidate') {
                cands.set(r.id, r);
            } else if (r.type === 'inbound-rtp' && r.kind === 'video') {
                if (r.framesPerSecond !== undefined) fps = Math.round(r.framesPerSecond);
                bytes = r.bytesReceived || 0;
            }
        });

        let activePair = selectedPairId ? pairs.get(selectedPairId) : null;
        if (!activePair) {
            let bestBytes = -1;
            pairs.forEach(p => {
                if (p.state === 'succeeded' || p.nominated || p.selected) {
                    const b = (p.bytesReceived || 0) + (p.bytesSent || 0);
                    if (p.selected || b > bestBytes) {
                        bestBytes = b;
                        activePair = p;
                    }
                }
            });
        }

        let routeTag = '';
        let routeMode = '';
        const isPrivateIp = addr => {
            if (!addr) return false;
            const a = addr.toLowerCase().trim();
            if (a.endsWith('.local') || a === '::1' || a.startsWith('fe80:') || a.startsWith('fc') || a.startsWith('fd')) return true;
            if (a.startsWith('10.') || a.startsWith('192.168.') || a.startsWith('127.') || a.startsWith('169.254.')) return true;
            if (a.startsWith('172.')) {
                const seg = parseInt(a.split('.')[1], 10);
                if (seg >= 16 && seg <= 31) return true;
            }
            return false;
        };
        if (activePair) {
            if (activePair.currentRoundTripTime !== undefined) {
                rtt = Math.round(activePair.currentRoundTripTime * 1000);
            }
            const lc = cands.get(activePair.localCandidateId);
            const rc = cands.get(activePair.remoteCandidateId);
            const lt = (lc ? lc.candidateType : '').toLowerCase();
            const rt = (rc ? rc.candidateType : '').toLowerCase();
            const la = lc ? (lc.address || lc.ip || '') : '';
            const ra = rc ? (rc.address || rc.ip || '') : '';
            if (lt === 'relay' || rt === 'relay') {
                routeMode = 'TURN';
                routeTag = ' · TURN';
            } else if ((la && ra) ? (isPrivateIp(la) && isPrivateIp(ra)) : (lt === 'host' && rt === 'host')) {
                routeMode = 'LAN';
                routeTag = ' · LAN';
            } else if (lt || rt) {
                routeMode = 'P2P';
                routeTag = ' · P2P';
            }
        }
        if (routeMode === 'TURN' && lastRouteMode !== 'TURN') {
            const np = $('route-notice-pill');
            if (np) {
                np.textContent = 'P2P 打洞未成功，已自动切换至 TURN 服务器中继';
                np.classList.add('show');
                clearTimeout(routeNoticeTimer);
                routeNoticeTimer = setTimeout(() => np.classList.remove('show'), 4500);
            }
        }
        if (routeMode) lastRouteMode = routeMode;

        const now = performance.now();
        let mbps = '';
        if (lastTs > 0 && bytes >= lastBytes) {
            mbps = ' · ' + (((bytes - lastBytes) * 8) / ((now - lastTs) * 1000)).toFixed(1) + ' Mbps';
        }
        lastBytes = bytes; lastTs = now;
        const v = $('remote-video');
        const res = v.videoWidth ? `${v.videoWidth}×${v.videoHeight} · ` : '';
        $('stat-badge').textContent = `${res}${rtt >= 0 ? rtt + ' ms' : '-- ms'} · ${fps >= 0 ? fps + ' fps' : '-- fps'}${mbps}${routeTag}`;
    }

    function wakeHud() {
        clearTimeout(hudTimer);
        $('hud-capsule').classList.remove('hidden');
        if ($('stage-wrap').classList.contains('active') && !$('collab-drawer').classList.contains('open')) {
            hudTimer = setTimeout(() => {
                if (!$('hud-capsule').matches(':hover')) $('hud-capsule').classList.add('hidden');
            }, 2600);
        }
    }

    function appendChat(text, self) {
        const d = document.createElement('div');
        d.className = 'bubble' + (self ? ' self' : '');
        d.textContent = text;
        const box = $('chat-box');
        box.appendChild(d);
        box.scrollTop = box.scrollHeight;
        if (!self && !$('collab-drawer').classList.contains('open')) toast(`新消息: ${text}`);
    }

    function stopLocalMic() {
        try {
            if (micSender && pc) pc.removeTrack(micSender);
        } catch {}
        micSender = null;
        if (micStream) {
            micStream.getTracks().forEach(t => t.stop());
            micStream = null;
        }
        if ($('btn-mic')) $('btn-mic').textContent = '麦克风: 关';
    }

    function teardownPeerOnly() {
        stopLocalMic();
        remoteAudioStream = null;
        clearInterval(statsTimer);
        clearTimeout(iceRecoverTimer);
        clearTimeout(firstFrameFallbackTimer);
        clearTimeout(routeNoticeTimer);
        lastRouteMode = '';
        $('reconnect-banner').classList.remove('show');
        $('route-notice-pill')?.classList.remove('show');
        try { if (ctlCh) ctlCh.close(); if (rtCh) rtCh.close(); if (fileCh) fileCh.close(); if (audioCh) audioCh.close(); if (pc) pc.close(); } catch {}
        ctlCh = rtCh = fileCh = audioCh = pc = null;
        nextAudioTime = 0;
        remoteDescReady = false;
        pendingIceCandidates = [];
        lastBytes = 0; lastTs = 0;
    }

    function teardownSession(reason) {
        teardownPeerOnly();
        $('stage-wrap').classList.remove('active');
        $('home-view').classList.remove('hidden-view');
        $('collab-drawer').classList.remove('open');
        $('remote-video').srcObject = null;
        $('remote-audio').srcObject = null;
        sessionId = '';
        resetLoadingUi(reason || '会话已结束');
        if (reason) toast(reason);
    }

    $('connect-form').addEventListener('submit', e => { e.preventDefault(); startInvite(); });
    $('btn-cancel-wait').addEventListener('click', () => {
        if (targetPeer && activeInviteId) {
            sendSig({ v: 2, type: 'session.reject', toUserId: targetPeer, inviteId: activeInviteId, reason: 'cancelled' });
        }
        teardownSession('已取消连接请求');
    });
    $('sel-quality').addEventListener('change', e => sendCtl('quality.set', { preset: e.target.value }));
    $('sel-display').addEventListener('change', e => sendCtl('display.select', { index: Number(e.target.value) }));
    $('btn-audio').addEventListener('click', () => {
        audioEnabled = !audioEnabled;
        userMutedAudio = !audioEnabled;
        const aud = $('remote-audio');
        aud.muted = !audioEnabled;
        if (audioEnabled) aud.play().catch(() => {});
        $('btn-audio').textContent = audioEnabled ? '声音: 开' : '声音: 关';
    });
    $('btn-mic').addEventListener('click', async () => {
        if (!pc) return;
        if (micStream) {
            stopLocalMic();
            try {
                const offer = await pc.createOffer();
                await pc.setLocalDescription(offer);
                sendSig({ v: 2, type: 'webrtc.offer', toUserId: targetPeer, sessionId, sdp: offer.sdp });
            } catch {}
            toast('已关闭麦克风');
            return;
        }
        if (!navigator.mediaDevices || !navigator.mediaDevices.getUserMedia) {
            toast('浏览器需在 HTTPS 或本机环境才允许开启麦克风');
            return;
        }
        try {
            micStream = await navigator.mediaDevices.getUserMedia({
                audio: { echoCancellation: true, noiseSuppression: true, autoGainControl: true }
            });
            const track = micStream.getAudioTracks()[0];
            if (track) {
                micSender = pc.addTrack(track, micStream);
                const offer = await pc.createOffer();
                await pc.setLocalDescription(offer);
                sendSig({ v: 2, type: 'webrtc.offer', toUserId: targetPeer, sessionId, sdp: offer.sdp });
                $('btn-mic').textContent = '麦克风: 开';
                toast('已开启语音对话，远端现在可以听到你的声音');
            }
        } catch {
            stopLocalMic();
            toast('无法访问麦克风，请检查浏览器权限');
        }
    });
    $('btn-scale').addEventListener('click', () => {
        stretch = !stretch;
        $('remote-video').classList.toggle('fill', stretch);
        $('btn-scale').textContent = stretch ? '铺满' : '等比';
    });
    $('btn-collab').addEventListener('click', () => { $('collab-drawer').classList.toggle('open'); wakeHud(); });
    $('btn-close-drawer').addEventListener('click', () => { $('collab-drawer').classList.remove('open'); wakeHud(); });
    $('btn-fs').addEventListener('click', () => {
        if (!document.fullscreenElement) document.documentElement.requestFullscreen().catch(() => {});
        else document.exitFullscreen().catch(() => {});
    });
    $('btn-hangup').addEventListener('click', () => {
        sendCtl('session.bye', { reason: 'user_hangup' });
        if (targetPeer && sessionId) sendSig({ v: 2, type: 'session.end', toUserId: targetPeer, sessionId, reason: 'user_hangup' });
        teardownSession('已断开远程连接');
    });
    const cleanUnload = () => {
        sendCtl('session.bye', { reason: 'tab_closed' });
        if (targetPeer && sessionId) sendSig({ v: 2, type: 'session.end', toUserId: targetPeer, sessionId, reason: 'tab_closed' });
        teardownPeerOnly();
    };
    window.addEventListener('pagehide', cleanUnload);
    window.addEventListener('beforeunload', cleanUnload);
    const sendChatMsg = () => {
        const t = $('chat-in').value.trim();
        if (!t) return;
        if (sendCtl('chat.text', { text: t, ts: Date.now() })) {
            appendChat(t, true);
            $('chat-in').value = '';
        }
    };
    $('btn-send-chat').addEventListener('click', sendChatMsg);
    $('chat-in').addEventListener('keydown', e => { if (e.key === 'Enter') sendChatMsg(); });
    $('btn-send-clip').addEventListener('click', async () => {
        try {
            const t = await navigator.clipboard.readText();
            if (t && sendCtl('clipboard.text', { text: t })) toast('已发送剪贴板文本至远端');
        } catch {
            toast('当前浏览器环境需手动在聊天框粘贴发送');
        }
    });
    $('btn-pick-file').addEventListener('click', () => $('file-picker').click());
    $('file-picker').addEventListener('change', e => {
        if (e.target.files && e.target.files[0]) sendFileBinary(e.target.files[0]);
        e.target.value = '';
    });

    parseUrlParams();
    bindVideoInput();
    connectSignaling(0);
})();
</script>
</body>
</html>)HTML";

} // namespace remote::signaling
