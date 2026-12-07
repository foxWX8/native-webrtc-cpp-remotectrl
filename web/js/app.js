import { rpc } from './rpc.js';
import { store } from './store.js';

const $ = (id) => document.getElementById(id);

let hudHideTimer = null;
let consentTickTimer = null;
let toastTimer = null;
let hitRegionRaf = 0;
let editingRemarkPeerId = '';
const dirtySettingsInputs = new Set();

function syncInputField(id, value) {
    const el = $(id);
    if (!el) return;
    if (document.activeElement === el || dirtySettingsInputs.has(id)) return;
    el.value = value;
}

function openRemarkModal(peerId, currentName) {
    editingRemarkPeerId = peerId;
    $('remark-peer-id-label').textContent = `设备 ID: ${peerId}`;
    $('input-peer-remark').value = currentName || '';
    $('remark-backdrop').classList.add('open');
    scheduleHitRegionSync();
    setTimeout(() => {
        const input = $('input-peer-remark');
        input?.focus();
        input?.select();
    }, 30);
}

function closeRemarkModal() {
    editingRemarkPeerId = '';
    $('remark-backdrop')?.classList.remove('open');
    scheduleHitRegionSync();
}

function showToast(text) {
    const el = $('toast-banner');
    if (!el) return;
    el.textContent = text;
    el.classList.add('visible');
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => {
        el.classList.remove('visible');
        scheduleHitRegionSync();
    }, 2800);
    scheduleHitRegionSync();
}

function wakeHud() {
    clearTimeout(hudHideTimer);
    if (!store.state.hudVisible) {
        store.update((s) => { s.hudVisible = true; });
    }
    const s = store.state.session;
    const onLiveVideo =
        store.state.activeView === 'session' &&
        s.role === 'controller' &&
        s.remoteVideoAvailable &&
        s.state === 'connected' &&
        !store.state.collabOpen;

    if (onLiveVideo) {
        hudHideTimer = setTimeout(() => {
            const capsule = $('capsule-toolbar');
            if (capsule && capsule.matches(':hover')) {
                wakeHud();
                return;
            }
            store.update((st) => { st.hudVisible = false; });
        }, 2400);
    }
}

// Sync physical pixel hit regions with C++ AppShell for DirectComposition input routing
function syncHitRegionsNow() {
    hitRegionRaf = 0;
    const dpr = window.devicePixelRatio || 1;
    const toPxRect = (el) => {
        if (!el) return { x: 0, y: 0, width: 0, height: 0 };
        const r = el.getBoundingClientRect();
        return {
            x: Math.round(r.left * dpr),
            y: Math.round(r.top * dpr),
            width: Math.max(0, Math.round(r.width * dpr)),
            height: Math.max(0, Math.round(r.height * dpr))
        };
    };

    const s = store.state.session;
    const videoVisible =
        store.state.activeView === 'session' &&
        s.role === 'controller' &&
        s.remoteVideoAvailable &&
        (s.state === 'connected' || s.state === 'reconnecting');

    document.documentElement.classList.toggle('video-passthrough', videoVisible);

    const stageEl = $('video-stage');
    const videoStage = toPxRect(stageEl);

    const overlays = [];
    if (videoVisible) {
        document.querySelectorAll('[data-hit-overlay="true"]').forEach((el) => {
            const style = window.getComputedStyle(el);
            if (
                style.display === 'none' ||
                style.visibility === 'hidden' ||
                style.pointerEvents === 'none' ||
                parseFloat(style.opacity || '1') < 0.05
            ) {
                return;
            }
            const rect = toPxRect(el);
            if (rect.width > 0 && rect.height > 0) {
                overlays.push(rect);
            }
        });
    }

    rpc.notify('ui.setHitRegions', { videoStage, videoVisible, overlays });
}

function scheduleHitRegionSync() {
    if (!hitRegionRaf) {
        hitRegionRaf = requestAnimationFrame(syncHitRegionsNow);
    }
}

function switchView(viewName) {
    store.update((s) => {
        s.activeView = viewName;
        s.hudVisible = true;
    });
    wakeHud();
}

function connectToPeer(peerId) {
    const clean = (peerId || '').trim();
    if (!clean) {
        showToast('请输入远端设备 ID');
        $('peer-id-input')?.focus();
        return;
    }
    rpc.call('session.connect', { peerId: clean })
        .then(() => switchView('session'))
        .catch((err) => showToast(err.message));
}

function populateSelectOptions(selectEl, items, currentValue) {
    if (!selectEl) return;
    const sig = JSON.stringify(items);
    if (selectEl.dataset.sig !== sig) {
        selectEl.dataset.sig = sig;
        selectEl.innerHTML = '';
        for (const item of items) {
            const opt = document.createElement('option');
            opt.value = String(item.value);
            opt.textContent = item.label;
            selectEl.appendChild(opt);
        }
    }
    if (currentValue !== undefined && currentValue !== null) {
        selectEl.value = String(currentValue);
    }
}

function render(state) {
    const { settings, presence, session, stats, consentPrompt } = state;

    // 1. Theme
    document.documentElement.setAttribute('data-theme', settings.effectiveTheme || 'light');
    const themeLabelMap = { system: '主题: 系统', light: '主题: 浅色', dark: '主题: 深色' };
    $('btn-cycle-theme').textContent = themeLabelMap[settings.themeMode] || '主题: 系统';

    // 2. Sidebar & Active View
    $('sidebar').classList.toggle('collapsed', state.sidebarCollapsed);
    const inActiveSession = session.state !== 'idle' && session.state !== 'closed';
    $('nav-session-btn').style.display = inActiveSession ? 'flex' : 'none';

    document.querySelectorAll('.nav-item[data-nav]').forEach((btn) => {
        btn.classList.toggle('active', btn.dataset.nav === state.activeView);
    });
    document.querySelectorAll('.view-pane').forEach((pane) => {
        pane.classList.toggle('active', pane.id === `view-${state.activeView}`);
    });

    // 3. Signaling Status Pill (exclude ephemeral web-* browser portals from desktop peer count)
    const desktopOnlinePeers = (presence.connected ? presence.onlinePeers || [] : []).filter(
        (p) => p.userId && !p.userId.startsWith('web-')
    );
    const refreshButton = $('btn-refresh-peers');
    refreshButton.disabled = !presence.connected || presence.proto < 2 || !!presence.refreshing;
    refreshButton.classList.toggle('spinning', !!presence.refreshing);
    refreshButton.title = !presence.connected ? '连接信令服务器后可刷新'
        : presence.proto < 2 ? '当前信令服务器不支持查询在线联系人'
        : '刷新在线联系人并清理离线记录';
    const pill = $('signal-pill');
    pill.classList.toggle('online', !!presence.connected);
    pill.classList.toggle('connecting', !presence.connected && presence.state === 'connecting');
    $('signal-text').textContent = presence.connected
        ? `在线 · ${desktopOnlinePeers.length} 台伙伴`
        : (presence.detail || '信令未连接');

    // 4. Local Name, Local ID & Home Greeting
    const localName = settings.localDeviceName || settings.localDeviceId || '我的电脑';
    $('sidebar-local-name').textContent = localName;
    $('sidebar-local-id').textContent = `ID: ${settings.localDeviceId || '--'}`;
    $('greeting-title').textContent = `你好，${localName}`;
    syncInputField('input-local-name', settings.localDeviceName || '');
    syncInputField('input-local-id', settings.localDeviceId || '');
    syncInputField('input-signal-host', settings.signalingHost || '127.0.0.1');
    syncInputField('input-signal-port', settings.signalingPort || 8001);
    syncInputField('input-web-base-url', settings.webBaseUrl || '');
    if ($('input-signal-secret') && document.activeElement !== $('input-signal-secret') && !dirtySettingsInputs.has('input-signal-secret')) {
        $('input-signal-secret').placeholder = settings.hasSignalingSecret
            ? '已保存密钥（输入新值覆盖）'
            : '未启用鉴权可留空';
    }
    syncInputField('input-stun-url', settings.stunUrl || '');
    syncInputField('input-turn-url', settings.turnUrl || '');
    syncInputField('input-turn-user', settings.turnUsername || '');
    if ($('input-turn-pass') && document.activeElement !== $('input-turn-pass') && !dirtySettingsInputs.has('input-turn-pass')) {
        $('input-turn-pass').placeholder = settings.hasTurnPassword
            ? '已配置密码（输入新值覆盖）'
            : 'TURN 密码';
    }

    // 5. Quality & Display Selectors
    const qualityItems = (session.qualityOptions || []).map((q) => ({
        value: q.preset,
        label: q.label
    }));
    if (qualityItems.length > 0) {
        populateSelectOptions($('home-quality-select'), qualityItems, settings.defaultQuality);
        populateSelectOptions($('capsule-quality-select'), qualityItems, session.qualityPreset);
    }

    const localDisplayItems = (session.displays || []).map((d) => ({
        value: d.index,
        label: `屏幕 ${d.index + 1} (${d.width}×${d.height})`
    }));
    if (localDisplayItems.length > 0) {
        populateSelectOptions($('host-default-display'), localDisplayItems, session.selectedDisplay);
        populateSelectOptions($('host-live-display'), localDisplayItems, session.selectedDisplay);
    }

    const remoteCount = Math.max(1, session.remoteDisplayCount || 1);
    const remoteDisplayItems = Array.from({ length: remoteCount }, (_, idx) => ({
        value: idx,
        label: `远端屏 ${idx + 1}`
    }));
    populateSelectOptions($('capsule-display-select'), remoteDisplayItems, session.selectedDisplay);
    $('capsule-display-select').style.display = remoteCount > 1 ? 'inline-flex' : 'none';

    // 6. Sidebar Online & Recent Peers (Two-Line: Custom Name on Top + Small ID Below)
    const remarks = settings.peerRemarks || {};
    const recentNameMap = new Map(
        (settings.recentPeers || []).map((r) => [r.peerId, r.displayName || r.alias || ''])
    );
    const resolveDisplayName = (peerId, liveName) => {
        if (remarks[peerId]) return remarks[peerId];
        if (liveName && liveName !== peerId) return liveName;
        const fromRecent = recentNameMap.get(peerId);
        if (fromRecent && fromRecent !== peerId) return fromRecent;
        return '未命名设备';
    };

    const mergedPeers = [];
    for (const p of desktopOnlinePeers) {
        mergedPeers.push({
            id: p.userId,
            name: resolveDisplayName(p.userId, p.displayName || p.deviceName),
            rawCustomName: remarks[p.userId] || p.deviceName || '',
            online: true,
            state: p.state
        });
    }

    const peerContainer = $('sidebar-peers');
    peerContainer.innerHTML = '';
    if (mergedPeers.length === 0) {
        const empty = document.createElement('div');
        empty.style.cssText = 'padding:10px 12px;font-size:12px;color:var(--text-muted);';
        empty.textContent = presence.connected ? '当前暂无其他在线联系人' : '信令连接后显示在线联系人';
        peerContainer.appendChild(empty);
    } else {
        for (const item of mergedPeers) {
            const row = document.createElement('div');
            row.className = 'peer-row';
            row.innerHTML = `
                <div class="peer-row-left">
                    <span class="signal-dot" style="background:var(--status-online)"></span>
                    <div class="peer-meta-stack">
                        <div class="peer-name-text"></div>
                        <div class="peer-id-subtext"></div>
                    </div>
                </div>
                <div class="peer-row-right">
                    <button type="button" class="peer-edit-btn" title="修改备注名称">✎</button>
                    <span class="peer-tag online">${item.state === 'busy' ? '会话中' : '在线'}</span>
                </div>
            `;
            row.querySelector('.peer-name-text').textContent = item.name;
            row.querySelector('.peer-id-subtext').textContent = item.id;
            row.querySelector('.peer-edit-btn').addEventListener('click', (e) => {
                e.stopPropagation();
                openRemarkModal(item.id, item.rawCustomName);
            });
            row.addEventListener('click', () => {
                $('peer-id-input').value = item.id;
                connectToPeer(item.id);
            });
            peerContainer.appendChild(row);
        }
    }

    // 7. Home Gemini Suggestion Cards (Name + Small ID + Quick Action)
    const grid = $('suggestion-grid');
    grid.innerHTML = '';
    const cards = [];
    for (const p of mergedPeers.slice(0, 2)) {
        cards.push({
            title: p.name,
            subId: `ID: ${p.id}`,
            desc: p.online ? '当前在线 · 点击发起远程桌面连接' : '最近连接联系人 · 点击一键重连',
            actionLabel: '发起连接 →',
            onClick: () => connectToPeer(p.id)
        });
    }
    cards.push({
        title: `${localName}（本机）`,
        subId: `ID: ${settings.localDeviceId}`,
        desc: '复制本机设备码发送给伙伴，即可接受对方远程协助',
        actionLabel: '复制设备码',
        onClick: () => {
            navigator.clipboard?.writeText(settings.localDeviceId || '');
            showToast('已复制本机设备码');
        }
    });
    cards.push({
        title: '受控安全与多屏切换',
        subId: '',
        desc: settings.unattendedAutoAccept ? '当前已开启无人值守自动接受' : '当前开启 30 秒交互式授权保护',
        actionLabel: '查看策略',
        onClick: () => switchView('host')
    });

    for (const c of cards.slice(0, 4)) {
        const btn = document.createElement('button');
        btn.type = 'button';
        btn.className = 'suggestion-card';
        btn.innerHTML = `
            <div>
                <div class="suggestion-title"></div>
                <div class="peer-id-subtext" style="margin-top:2px;"></div>
                <div class="suggestion-desc"></div>
            </div>
            <div class="suggestion-footer"><span></span></div>
        `;
        btn.querySelector('.suggestion-title').textContent = c.title;
        const subIdEl = btn.querySelector('.peer-id-subtext');
        if (c.subId) {
            subIdEl.textContent = c.subId;
        } else {
            subIdEl.style.display = 'none';
        }
        btn.querySelector('.suggestion-desc').textContent = c.desc;
        btn.querySelector('.suggestion-footer span').textContent = c.actionLabel;
        btn.addEventListener('click', c.onClick);
        grid.appendChild(btn);
    }

    // 8. Active Session View & Floating Capsule
    const showVideoCanvas =
        session.role === 'controller' &&
        session.remoteVideoAvailable &&
        (session.state === 'connected' || session.state === 'reconnecting');

    $('session-overlay').style.display = showVideoCanvas ? 'none' : 'flex';
    $('session-overlay-title').textContent =
        session.role === 'host'
            ? `${session.remotePeerId || '远端主控'} 正在访问此电脑`
            : `${session.displayText || '连接中'} ${session.remotePeerId ? '· ' + session.remotePeerId : ''}`;
    $('session-overlay-desc').textContent = session.reason || '正在建立加密传输通道...';
    $('session-role-pill').textContent = session.role === 'host' ? '本机被控中' : '主控端';

    const hostControls = $('host-live-controls');
    hostControls.style.display = session.role === 'host' ? 'flex' : 'none';
    $('chk-live-input').checked = !!session.permissions?.input;
    $('chk-live-clipboard').checked = !!session.permissions?.clipboard;

    // Capsule Toolbar
    const capsule = $('capsule-toolbar');
    capsule.style.display = session.role === 'controller' && inActiveSession ? 'flex' : 'none';
    const hideHud = showVideoCanvas && !state.hudVisible && !state.collabOpen;
    capsule.classList.toggle('hud-hidden', hideHud);
    $('topbar').classList.toggle('hud-hidden', hideHud);

    const rtt = stats.rttMs >= 0 ? `${Math.round(stats.rttMs)} ms` : '-- ms';
    const fps = stats.fps >= 0 ? `${Math.round(stats.fps)} fps` : '-- fps';
    const mbps = stats.bitrateMbps >= 0 ? `${stats.bitrateMbps.toFixed(1)} Mbps` : '';
    const shortRoute = stats.relayed
        ? ' · TURN'
        : (stats.route ? (stats.route.includes('局域网') ? ' · LAN' : ' · P2P') : '');
    const telemetryEl = $('capsule-telemetry');
    telemetryEl.textContent =
        `${rtt} · ${fps}${mbps ? ' · ' + mbps : ''}${shortRoute}${stats.hwEncode ? ' · HW' : ''}`;
    telemetryEl.title = stats.route ? `传输路径: ${stats.route}` : '实时链路指标';

    $('capsule-audio-select').value = session.audioMode || 'off';
    $('btn-capsule-scale').textContent = session.stretchToFill ? '铺满' : '等比';
    $('btn-capsule-fullscreen').textContent = state.window.fullscreen ? '退出全屏' : '全屏';

    // 9. Host & Settings Switches
    const allowInput = settings.allowInputByDefault ?? settings.allowInputDefault ?? true;
    const allowClipboard = settings.allowClipboardByDefault ?? settings.allowClipboardDefault ?? true;
    $('chk-default-input').checked = !!allowInput;
    $('chk-default-clipboard').checked = !!allowClipboard;
    $('chk-unattended').checked = !!settings.unattendedAutoAccept;
    $('chk-smooth-scaling').checked = !!session.smoothScaling;

    // Trusted Devices List
    const trustedBox = $('trusted-devices-list');
    trustedBox.innerHTML = '';
    if (!settings.trustedDevices || settings.trustedDevices.length === 0) {
        trustedBox.innerHTML = '<div class="card-subtitle">暂无已信任的主控设备</div>';
    } else {
        for (const peerId of settings.trustedDevices) {
            const row = document.createElement('div');
            row.className = 'setting-row';
            row.innerHTML = `<span style="font-family:var(--font-mono);"></span><button type="button" class="btn-secondary">移除</button>`;
            row.querySelector('span').textContent = peerId;
            row.querySelector('button').addEventListener('click', () => {
                rpc.call('settings.removeTrusted', { peerId });
            });
            trustedBox.appendChild(row);
        }
    }

    // 10. Collaboration Drawer
    $('collab-drawer').classList.toggle('open', state.collabOpen && inActiveSession);
    $('file-progress-text').textContent = state.fileTransferText;
    const msgBox = $('collab-messages');
    msgBox.innerHTML = '';
    for (const m of session.chatMessages || []) {
        const div = document.createElement('div');
        div.className = `chat-bubble ${m.sender === 'self' ? 'self' : ''}`;
        div.textContent = m.text;
        msgBox.appendChild(div);
    }
    msgBox.scrollTop = msgBox.scrollHeight;

    // 11. Logs
    const logBox = $('logs-container');
    logBox.innerHTML = '';
    for (const l of (state.logs || []).slice(0, 60)) {
        const item = document.createElement('div');
        item.className = 'log-item';
        item.innerHTML = `<span style="color:var(--text-muted)">[${l.time}]</span><strong>[${l.module}]</strong><span></span>`;
        item.querySelector('span:last-child').textContent =
            l.detail ? `${l.title} — ${l.detail}` : l.title;
        logBox.appendChild(item);
    }

    // 12. Consent Modal
    const modal = $('consent-backdrop');
    if (consentPrompt && consentPrompt.inviteId) {
        modal.classList.add('open');
        $('consent-caller-title').textContent =
            `${consentPrompt.controllerName || consentPrompt.callerId} 请求连接此电脑`;
        $('consent-desc').textContent =
            `设备 ID: ${consentPrompt.callerId} · 授权后将共享桌面屏幕${consentPrompt.permissions?.input ? '及键鼠控制' : ''}`;
        $('consent-timer').textContent = `${consentPrompt.remainingSeconds ?? 30} 秒后自动拒绝`;
    } else {
        modal.classList.remove('open');
    }

    scheduleHitRegionSync();
}

function bindEvents() {
    // Window chrome
    $('topbar-drag-region').addEventListener('mousedown', (e) => {
        if (e.target.closest('button')) return;
        if (e.detail === 2) {
            rpc.call('window.toggleMaximize');
        } else {
            rpc.call('window.startDrag');
        }
    });
    $('btn-win-min').addEventListener('click', () => rpc.call('window.minimize'));
    $('btn-win-max').addEventListener('click', () => rpc.call('window.toggleMaximize'));
    $('btn-win-close').addEventListener('click', () => rpc.call('window.close'));

    // Sidebar & Navigation
    $('btn-toggle-sidebar').addEventListener('click', () => {
        store.update((s) => { s.sidebarCollapsed = !s.sidebarCollapsed; });
    });
    $('btn-refresh-peers').addEventListener('click', () => {
        store.update((s) => { s.presence.refreshing = true; });
        rpc.call('presence.refreshAndClean')
            .catch((err) => {
                store.update((s) => { s.presence.refreshing = false; });
                showToast(err.message);
            });
    });
    $('btn-new-session').addEventListener('click', () => {
        switchView('home');
        setTimeout(() => $('peer-id-input')?.focus(), 40);
    });
    document.querySelectorAll('.nav-item[data-nav]').forEach((btn) => {
        btn.addEventListener('click', () => switchView(btn.dataset.nav));
    });

    // Theme Cycle
    $('btn-cycle-theme').addEventListener('click', () => {
        const order = ['system', 'light', 'dark'];
        const next = order[(order.indexOf(store.state.settings.themeMode) + 1) % order.length];
        rpc.call('settings.update', { themeMode: next });
    });

    // Copy Local ID
    const copyId = () => {
        const id = store.state.settings.localDeviceId;
        if (id) {
            navigator.clipboard?.writeText(id);
            showToast(`已复制本机设备码: ${id}`);
        }
    };
    $('btn-copy-id').addEventListener('click', copyId);
    $('btn-home-copy-id').addEventListener('click', copyId);
    $('btn-home-web-link')?.addEventListener('click', () => {
        rpc.call('session.createWebLink')
            .then((res) => {
                showToast(`已复制浏览器远控链接 (${res.expiresMinutes}分钟内有效): ${res.url}`);
            })
            .catch((err) => showToast(err.message));
    });
    $('btn-home-host-cfg').addEventListener('click', () => switchView('host'));

    // Home Connect Form
    $('connect-form').addEventListener('submit', (e) => {
        e.preventDefault();
        connectToPeer($('peer-id-input').value);
    });
    $('home-quality-select').addEventListener('change', (e) => {
        rpc.call('settings.update', { defaultQuality: e.target.value });
    });

    // Session Capsule & Overlay Controls
    document.addEventListener('mousemove', wakeHud, { passive: true });
    window.addEventListener('resize', scheduleHitRegionSync);

    const hangup = () => {
        rpc.call('session.disconnect', { reason: '用户主动结束会话' });
        store.update((s) => {
            s.collabOpen = false;
            s.activeView = 'home';
        });
    };
    $('btn-overlay-hangup').addEventListener('click', hangup);
    $('btn-capsule-disconnect').addEventListener('click', hangup);

    const toggleCollab = () => {
        store.update((s) => { s.collabOpen = !s.collabOpen; });
        wakeHud();
    };
    $('btn-overlay-chat').addEventListener('click', toggleCollab);
    $('btn-capsule-chat').addEventListener('click', toggleCollab);
    $('btn-close-collab').addEventListener('click', () => {
        store.update((s) => { s.collabOpen = false; });
        wakeHud();
    });

    $('capsule-quality-select').addEventListener('change', (e) => {
        rpc.call('session.setQuality', { preset: e.target.value }).catch((err) => showToast(err.message));
    });
    $('capsule-display-select').addEventListener('change', (e) => {
        rpc.call('session.selectDisplay', { index: Number(e.target.value) }).catch((err) => showToast(err.message));
    });
    $('capsule-audio-select').addEventListener('change', (e) => {
        rpc.call('session.setAudio', { mode: e.target.value });
    });
    $('btn-capsule-scale').addEventListener('click', () => {
        rpc.call('session.setVideoOptions', { stretchToFill: !store.state.session.stretchToFill });
    });
    $('btn-capsule-fullscreen').addEventListener('click', () => {
        rpc.call('window.setFullscreen', { fullscreen: !store.state.window.fullscreen });
    });

    // Host Live Controls
    const syncLivePerms = () => {
        rpc.call('session.setPermissions', {
            screen: true,
            input: $('chk-live-input').checked,
            clipboard: $('chk-live-clipboard').checked,
            file: true
        });
    };
    $('chk-live-input').addEventListener('change', syncLivePerms);
    $('chk-live-clipboard').addEventListener('change', syncLivePerms);
    $('host-live-display').addEventListener('change', (e) => {
        rpc.call('session.selectDisplay', { index: Number(e.target.value) }).catch((err) => showToast(err.message));
    });

    // Host & Settings View Controls
    $('chk-default-input').addEventListener('change', (e) => {
        const checked = e.target.checked;
        store.update((s) => {
            s.settings.allowInputByDefault = checked;
            s.settings.allowInputDefault = checked;
        });
        rpc.call('settings.update', { allowInputByDefault: checked, allowInputDefault: checked })
            .then(() => showToast(checked ? '已开启默认远端键鼠操作' : '已关闭默认远端键鼠操作（仅允许观看画面）'))
            .catch((err) => showToast(err.message));
    });
    $('chk-default-clipboard').addEventListener('change', (e) => {
        const checked = e.target.checked;
        store.update((s) => {
            s.settings.allowClipboardByDefault = checked;
            s.settings.allowClipboardDefault = checked;
        });
        rpc.call('settings.update', { allowClipboardByDefault: checked, allowClipboardDefault: checked })
            .then(() => showToast(checked ? '已开启默认双向剪贴板同步' : '已关闭默认双向剪贴板同步'))
            .catch((err) => showToast(err.message));
    });
    $('chk-unattended').addEventListener('change', (e) => {
        const checked = e.target.checked;
        store.update((s) => {
            s.settings.unattendedAutoAccept = checked;
        });
        rpc.call('settings.update', { unattendedAutoAccept: checked })
            .then(() => showToast(checked ? '已开启无人值守自动接受连接' : '已关闭无人值守（恢复 30 秒交互确认）'))
            .catch((err) => showToast(err.message));
    });
    $('host-default-display').addEventListener('change', (e) => {
        rpc.call('session.selectDisplay', { index: Number(e.target.value) }).catch((err) => showToast(err.message));
    });
    $('btn-refresh-displays').addEventListener('click', () => {
        rpc.call('session.refreshDisplays').then(() => showToast('显示器列表已刷新'));
    });

    [
        'input-local-name', 'input-local-id', 'input-signal-host',
        'input-signal-port', 'input-web-base-url', 'input-signal-secret',
        'input-stun-url', 'input-turn-url', 'input-turn-user', 'input-turn-pass'
    ].forEach((id) => {
        $(id)?.addEventListener('input', () => dirtySettingsInputs.add(id));
    });

    $('btn-save-local-name')?.addEventListener('click', () => {
        rpc.call('settings.update', { localDeviceName: $('input-local-name').value.trim() })
            .then(() => {
                dirtySettingsInputs.delete('input-local-name');
                showToast('本机名称已更新并同步至在线列表');
            })
            .catch((err) => showToast(err.message));
    });
    $('btn-save-local-id').addEventListener('click', () => {
        rpc.call('settings.update', { localDeviceId: $('input-local-id').value.trim() })
            .then(() => {
                dirtySettingsInputs.delete('input-local-id');
                showToast('本机设备 ID 已更新');
            })
            .catch((err) => showToast(err.message));
    });
    $('btn-remark-cancel')?.addEventListener('click', closeRemarkModal);
    $('remark-form')?.addEventListener('submit', (e) => {
        e.preventDefault();
        if (!editingRemarkPeerId) return;
        const peerId = editingRemarkPeerId;
        const remark = $('input-peer-remark').value.trim();
        closeRemarkModal();
        rpc.call('settings.setPeerRemark', { peerId, remark })
            .then(() => showToast(remark ? `已将 ${peerId} 备注为“${remark}”` : '已恢复默认设备名'))
            .catch((err) => showToast(err.message));
    });
    $('btn-reconnect-signal').addEventListener('click', () => {
        const host = $('input-signal-host').value.trim() || '127.0.0.1';
        const port = Number($('input-signal-port').value) || 8001;
        const payload = {
            signalingHost: host,
            signalingPort: port,
            webBaseUrl: $('input-web-base-url')?.value.trim() || ''
        };
        const secretVal = $('input-signal-secret')?.value || '';
        if (secretVal.length > 0) {
            payload.signalingSecret = secretVal;
        }
        rpc.call('settings.update', payload)
            .then(() => {
                dirtySettingsInputs.delete('input-signal-host');
                dirtySettingsInputs.delete('input-signal-port');
                dirtySettingsInputs.delete('input-web-base-url');
                dirtySettingsInputs.delete('input-signal-secret');
                if ($('input-signal-secret')) $('input-signal-secret').value = '';
                return rpc.call('signaling.connect', { host, port });
            })
            .then(() => showToast(`正在连接信令 ${host}:${port}...`))
            .catch((err) => showToast(err.message));
    });
    $('btn-save-ice')?.addEventListener('click', () => {
        const payload = {
            stunUrl: $('input-stun-url')?.value.trim() || '',
            turnUrl: $('input-turn-url')?.value.trim() || '',
            turnUsername: $('input-turn-user')?.value.trim() || ''
        };
        const passVal = $('input-turn-pass')?.value || '';
        if (passVal.length > 0) {
            payload.turnPassword = passVal;
        }
        rpc.call('settings.update', payload)
            .then(() => {
                dirtySettingsInputs.delete('input-stun-url');
                dirtySettingsInputs.delete('input-turn-url');
                dirtySettingsInputs.delete('input-turn-user');
                dirtySettingsInputs.delete('input-turn-pass');
                if ($('input-turn-pass')) $('input-turn-pass').value = '';
                showToast('STUN / TURN 穿透配置已保存，下次会话生效');
            })
            .catch((err) => showToast(err.message));
    });
    $('chk-smooth-scaling').addEventListener('change', (e) => {
        rpc.call('session.setVideoOptions', { smoothScaling: e.target.checked });
    });
    $('btn-export-diag').addEventListener('click', () => {
        rpc.call('diagnostics.export')
            .then((res) => showToast(`已导出诊断报告: ${res.savedPath}`))
            .catch((err) => showToast(err.message));
    });

    // Chat & File Transfer
    $('collab-form').addEventListener('submit', (e) => {
        e.preventDefault();
        const input = $('collab-input');
        const text = input.value.trim();
        if (!text) return;
        rpc.call('session.sendChat', { text })
            .then(() => { input.value = ''; })
            .catch((err) => showToast(err.message));
    });
    $('btn-send-file').addEventListener('click', () => {
        rpc.call('session.pickAndSendFile')
            .then((res) => {
                if (!res.cancelled) showToast('已开始发送文件');
            })
            .catch((err) => showToast(err.message));
    });

    // Consent Dialog Buttons
    const replyConsent = (approved) => {
        const p = store.state.consentPrompt;
        if (!p || !p.inviteId) return;
        rpc.call('consent.respond', {
            inviteId: p.inviteId,
            approved,
            rememberTrusted: $('chk-consent-trust').checked
        });
        $('chk-consent-trust').checked = false;
    };
    $('btn-consent-accept').addEventListener('click', () => replyConsent(true));
    $('btn-consent-reject').addEventListener('click', () => replyConsent(false));
}

function registerRpcNotifications() {
    const applyBootstrap = (payload) => {
        if (!payload || !payload.settings) return;
        store.update((s) => {
            s.settings = payload.settings;
            if (payload.presence) s.presence = payload.presence;
            if (payload.session) s.session = payload.session;
            if (payload.stats) s.stats = payload.stats;
            s.consentPrompt = payload.consentPrompt || null;
            if (Array.isArray(payload.logs)) s.logs = payload.logs;
            if (payload.window) s.window = payload.window;
        });
    };

    rpc.on('event.app.ready', applyBootstrap);

    rpc.on('event.settings.updated', (settings) => {
        store.update((s) => { s.settings = settings; });
    });

    rpc.on('event.signaling.stateChanged', () => {
        rpc.call('app.bootstrap').then(applyBootstrap);
    });

    rpc.on('event.presence.updated', (data) => {
        store.update((s) => {
            if (Array.isArray(data.onlinePeers)) {
                s.presence.onlinePeers = data.onlinePeers;
            }
        });
    });

    rpc.on('event.presence.refreshFinished', ({ error, purgedCount }) => {
        store.update((s) => { s.presence.refreshing = false; });
        showToast(error || (purgedCount
            ? `已清理 ${purgedCount} 条离线记录`
            : '在线联系人已刷新'));
    });

    rpc.on('event.session.stateChanged', (sessionSnap) => {
        const prevState = store.state.session.state;
        store.update((s) => {
            s.session = sessionSnap;
            if (
                sessionSnap.state !== 'idle' &&
                sessionSnap.state !== 'closed' &&
                sessionSnap.state !== 'awaiting_consent'
            ) {
                s.activeView = 'session';
            } else if (
                (sessionSnap.state === 'idle' || sessionSnap.state === 'closed') &&
                prevState !== 'idle' &&
                s.activeView === 'session'
            ) {
                s.activeView = 'home';
                s.collabOpen = false;
            }
        });
        wakeHud();
    });

    rpc.on('event.stats.updated', (stats) => {
        store.update((s) => { s.stats = stats; });
    });

    rpc.on('event.consent.prompt', ({ prompt }) => {
        clearInterval(consentTickTimer);
        store.update((s) => { s.consentPrompt = prompt || null; });
        if (prompt && prompt.inviteId) {
            consentTickTimer = setInterval(() => {
                const cur = store.state.consentPrompt;
                if (!cur || !cur.remainingSeconds || cur.remainingSeconds <= 1) {
                    clearInterval(consentTickTimer);
                    return;
                }
                store.update((s) => {
                    if (s.consentPrompt) {
                        s.consentPrompt.remainingSeconds -= 1;
                    }
                });
            }, 1000);
        }
    });

    rpc.on('event.chat.message', (entry) => {
        store.update((s) => {
            const list = s.session.chatMessages || [];
            list.push(entry);
            s.session.chatMessages = list;
            if (entry.sender === 'peer' && !s.collabOpen) {
                showToast(`收到来自 ${entry.peerId} 的消息: ${entry.text}`);
            }
        });
    });

    rpc.on('event.file.progress', (ev) => {
        const label = ev.direction === 'send' ? '发送' : '接收';
        store.update((s) => {
            if (ev.state === 'completed') {
                s.fileTransferText = `${label}完成: ${ev.fileName}`;
                showToast(
                    ev.savedPath
                        ? `文件已保存至: ${ev.savedPath}`
                        : `文件发送完成: ${ev.fileName}`
                );
            } else {
                s.fileTransferText = `${label}中 (${ev.percent}%): ${ev.fileName}`;
            }
        });
    });

    rpc.on('event.log.added', (entry) => {
        store.update((s) => {
            s.logs = [entry, ...(s.logs || [])].slice(0, 100);
        });
    });

    rpc.on('event.window.stateChanged', (win) => {
        store.update((s) => { s.window = win; });
    });
}

store.subscribe(render);
bindEvents();
registerRpcNotifications();
rpc.call('app.bootstrap').then((data) => {
    if (data && data.settings) {
        store.update((s) => {
            s.settings = data.settings;
            s.presence = data.presence || s.presence;
            s.session = data.session || s.session;
            s.stats = data.stats || s.stats;
            s.consentPrompt = data.consentPrompt || null;
            s.logs = data.logs || [];
            s.window = data.window || s.window;
        });
    }
});
