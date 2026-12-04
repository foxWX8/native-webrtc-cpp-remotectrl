// Unidirectional Reactive UI Store
export const store = {
    state: {
        activeView: 'home', // 'home' | 'session' | 'host' | 'settings'
        sidebarCollapsed: false,
        collabOpen: false,
        hudVisible: true,
        settings: {
            localDeviceId: '',
            localDeviceName: '',
            themeMode: 'system',
            effectiveTheme: 'light',
            signalingHost: '127.0.0.1',
            signalingPort: 8001,
            webBaseUrl: '',
            hasSignalingSecret: false,
            stunUrl: 'stun:stun.l.google.com:19302',
            turnUrl: '',
            turnUsername: '',
            hasTurnPassword: false,
            defaultQuality: '2k30',
            allowInputByDefault: true,
            allowClipboardByDefault: true,
            allowInputDefault: true,
            allowClipboardDefault: true,
            unattendedAutoAccept: false,
            trustedDevices: [],
            recentPeers: [],
            peerRemarks: {}
        },
        presence: {
            connected: false,
            state: 'disconnected',
            detail: '未连接',
            onlinePeers: []
        },
        session: {
            state: 'idle',
            displayText: '就绪',
            reason: '',
            role: 'none',
            remotePeerId: '',
            controlReady: false,
            remoteVideoAvailable: false,
            stretchToFill: false,
            smoothScaling: true,
            displays: [],
            selectedDisplay: 0,
            remoteDisplayCount: 1,
            qualityOptions: [],
            qualityPreset: '2k30',
            permissions: { screen: true, input: true, clipboard: true, file: true },
            audioMode: 'off',
            chatMessages: []
        },
        stats: {
            rttMs: -1,
            fps: -1,
            bitrateMbps: -1,
            route: '',
            hwEncode: false
        },
        consentPrompt: null,
        fileTransferText: '支持 50 MB 以内文件直传至 Downloads\\RemoteCtrl',
        logs: [],
        window: { maximized: false, fullscreen: false }
    },

    _subscribers: new Set(),

    subscribe(fn) {
        this._subscribers.add(fn);
    },

    update(mutator) {
        mutator(this.state);
        for (const fn of this._subscribers) {
            fn(this.state);
        }
    }
};
