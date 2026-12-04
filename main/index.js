(function () {
    'use strict';

    /* ====================================================================== *
     * 1. Protocol Constants & Centralized Application State                  *
     * ====================================================================== */

    const VIEW_IDS = [
        'mainControlView',
        'abControlView',
        'abActiveView',
        'abResultsView',
        'abxControlView',
        'abxActiveView',
        'abxResultsView',
        'otaView',
        'diagView',
        'webhookView',
    ];

    const POWER_MODE = {
        AUTO: 0,
        FORCE_ON: 1,
        FORCE_OFF: 2,
    };

    const POWER_STATE = {
        OFF: 0,
        COOLDOWN: 1,
        POWERING_ON: 2,
        ON: 3,
        SHUTTING_DOWN: 4,
    };

    const BLIND_MODE = {
        NONE: 0,
        AB: 1,
        ABX: 2,
    };

    const ABX_SLOT = {
        A: 0,
        B: 1,
        X: 2,
    };

    const FIR_MODE = {
        INPUT: 0,
        OUTPUT: 1,
    };

    const VOLUME_MIN_DB = -96.0;
    const VOLUME_SOFT_MAX_DB = 0.0;
    const VOLUME_BOOST_MAX_DB = 18.0;
    const VOLUME_STEP_DB = 0.5;
    const VOLUME_MAX_TAP_JUMP_DB = 6.0;
    const VOLUME_THROTTLE_MS = 150;
    const VOLUME_ECHO_SETTLE_MS = 380;

    const WS_RECONNECT_MIN_MS = 1000;
    const WS_RECONNECT_MAX_MS = 15000;
    const WS_HEARTBEAT_INTERVAL_MS = 25000;
    const WS_LIVENESS_TIMEOUT_MS = 55000;
    const WS_WAKE_CHECK_MS = 4000;
    const OPTIMISTIC_REVERT_MS = 1200;

    const SCAN_SOURCE_LABELS = {
        1: 'Scan (XLR)',
        2: 'Scan (RCA)',
        3: 'Scan (High-Level)',
        4: 'Scan (SPDIF)',
        5: 'Scan (AES)',
        6: 'Scan (OPT)',
        7: 'Scan (EXT)',
    };

    const SOURCE_NAMES = {
        0: 'Scan',
        1: 'XLR',
        2: 'RCA',
        3: 'High-Level',
        4: 'SPDIF',
        5: 'AES',
        6: 'OPT',
        7: 'EXT',
    };

    const ALL_SOURCES = [
        { value: 0, label: 'Scan' },
        { value: 1, label: 'XLR' },
        { value: 2, label: 'RCA' },
        { value: 3, label: 'High-Level' },
        { value: 4, label: 'SPDIF' },
        { value: 5, label: 'AES' },
        { value: 6, label: 'OPT' },
        { value: 7, label: 'EXT' },
    ];
    const SOURCE_MASK_ALL = 0xFF;

    const AppState = {
        wsConnected: false,
        usbConnected: false,
        hasSyncedVolume: false,
        firCapable: true,
        isIdentityMasked: false,
        ampChannels: 0,
        supportedSourcesMask: SOURCE_MASK_ALL,
        activeView: 'mainControlView',
        currentPreset: 0,
        presetSources: [0, 0, 0],
        presetOffsetsDb: [0, 0, 0],
        sourceRevertTimers: [null, null, null],
        presetFirLoaded: [false, false, false],
        presetFirOn: [false, false, false],
        serverTestMode: BLIND_MODE.NONE,
        prevBlindTest: {
            mode: BLIND_MODE.NONE,
            isRunning: false,
            isFinished: false,
        },
        isTestSwitching: false,
        isSegmentLiked: false,
        isUnmutedAbRunning: false,

        power: {
            mode: POWER_MODE.AUTO,
            state: POWER_STATE.OFF,
            relayOn: false,
            vbusFault: false,
            crashLockout: false,
            ecoSleep: false,
            ecoSleeping: false,
            activeTriggerPreset: 0,
            offDelayRemainingMs: 0,
            cooldownRemainingMs: 0,
            receivedAtMs: 0,
            countdownInterval: null,
            ecoRevertTimer: null,
        },

        volume: {
            currentDb: -40.0,
            lastServerDb: null,
            boostUnlocked: false,
            isDragging: false,
            pointerJustStarted: false,
            justFinishedDragAtMs: 0,
            ignoreEchoUntilMs: 0,
            throttleTimer: null,
            echoSyncTimer: null,
            pendingSendDb: null,
            clampHintTimer: null,
        },

        ab: {
            startTimeMs: 0,
            timerInterval: null,
            likeTapTimer: null,
        },
    };

    /* ====================================================================== *
     * 2. Helpers, View Router, & Scoped Control Enablement                   *
     * ====================================================================== */

    function snapHalfDb(value) {
        return Math.round(value * 2) / 2;
    }

    function clampVolume(db, boostUnlocked) {
        const maxDb = boostUnlocked ? VOLUME_BOOST_MAX_DB : VOLUME_SOFT_MAX_DB;
        return Math.min(maxDb, Math.max(VOLUME_MIN_DB, snapHalfDb(db)));
    }

    function formatDb(db) {
        const rounded = snapHalfDb(db);
        const prefix = rounded > 0 ? '+' : '';
        return `${prefix}${rounded.toFixed(1)} dB`;
    }

    function formatSignedDb(db) {
        const num = Number(db) || 0;
        const prefix = num > 0.004 ? '+' : '';
        const decimals = Math.abs(Math.round(num * 10) - num * 10) > 1e-3 ? 2 : 1;
        return `${prefix}${num.toFixed(decimals)} dB`;
    }

    function formatDurationMs(ms) {
        const safeMs = Math.max(0, Number(ms) || 0);
        const totalSeconds = Math.floor(safeMs / 1000);
        const minutes = Math.floor(totalSeconds / 60).toString().padStart(2, '0');
        const seconds = (totalSeconds % 60).toString().padStart(2, '0');
        return `${minutes}:${seconds}`;
    }

    function setPressedState(el, pressed) {
        const isPressed = Boolean(pressed);
        el.classList.toggle('active', isPressed);
        el.setAttribute('aria-pressed', isPressed ? 'true' : 'false');
    }

    const Router = {
        switchView(targetViewId) {
            VIEW_IDS.forEach((viewId) => {
                const el = document.getElementById(viewId);
                if (el) {
                    el.style.display = viewId === targetViewId ? 'block' : 'none';
                }
            });

            const footerEl = document.getElementById('appFooter');
            if (footerEl) {
                footerEl.hidden =
                    targetViewId === 'abActiveView' ||
                    targetViewId === 'abxActiveView' ||
                    targetViewId === 'otaView' ||
                    targetViewId === 'diagView' ||
                    targetViewId === 'webhookView';
            }

            if (targetViewId !== 'diagView' && AppState.activeView === 'diagView') {
                DiagController.onLeave();
            }
            if (targetViewId !== 'webhookView' && AppState.activeView === 'webhookView') {
                WebhookController.onLeave();
            }

            const enteringAbActive =
                targetViewId === 'abActiveView' && AppState.activeView !== 'abActiveView';
            const leavingAbActive =
                targetViewId !== 'abActiveView' && AppState.activeView === 'abActiveView';

            AppState.activeView = targetViewId;

            if (enteringAbActive) {
                BlindTestController.ensureTimerRunning();
            } else if (leavingAbActive) {
                BlindTestController.stopTimer();
            }

            if (targetViewId === 'abControlView') {
                BlindTestController.updateSetupSourceHint('abPresetA', 'abPresetB', 'abSetupWarning');
            } else if (targetViewId === 'abxControlView') {
                BlindTestController.updateSetupSourceHint('abxPresetA', 'abxPresetB', 'abxSetupWarning');
            }
        },

        syncControlStates() {
            const wsReady = AppState.wsConnected;
            const ampReady = AppState.wsConnected && AppState.usbConnected;

            document.querySelectorAll('.ws-control').forEach((el) => {
                el.disabled = !wsReady;
            });

            document.querySelectorAll('.amp-control').forEach((el) => {
                el.disabled = !ampReady;
            });

            /* Keep per-preset FIR buttons disabled unless DSP supports FIR and
             * that preset has a FIR filter uploaded (and identity is unmasked). */
            [1, 2, 3].forEach((preset) => {
                const firBtn = document.getElementById(`firBtn${preset}`);
                if (firBtn) {
                    const canToggleFir =
                        ampReady &&
                        !AppState.isIdentityMasked &&
                        AppState.firCapable &&
                        Boolean(AppState.presetFirLoaded[preset - 1]);
                    firBtn.disabled = !canToggleFir;
                }
            });

            /* During an active blind switch mute window, lock test voting/slot
             * and volume/mute buttons so DSP reload muting cannot be interrupted. */
            if (ampReady && AppState.isTestSwitching) {
                [
                    'volumeSlider',
                    'volDownBtn',
                    'volUpBtn',
                    'muteBtn',
                    'boostUnlockBtn',
                    'abLikeBtn',
                    'abxPresetABtn',
                    'abxPresetBBtn',
                    'abxPresetXBtn',
                    'abxGuessABtn',
                    'abxGuessBBtn',
                ].forEach((id) => {
                    const btn = document.getElementById(id);
                    if (btn) {
                        btn.disabled = true;
                    }
                });
            }

            if (ampReady && AppState.isSegmentLiked) {
                const likeBtn = document.getElementById('abLikeBtn');
                if (likeBtn) {
                    likeBtn.disabled = true;
                }
            }

            document.body.classList.toggle('connected', ampReady);
            OtaController.syncUi();
        },
    };

    /* ====================================================================== *
     * 3. Power Mode Controls & Telemetry Banner                              *
     * ====================================================================== */

    const PowerControls = {
        init() {
            document.querySelectorAll('[data-power-mode]').forEach((btn) => {
                btn.addEventListener('click', () => {
                    const mode = parseInt(btn.getAttribute('data-power-mode'), 10);
                    WsClient.sendCommand('set_power_mode', mode);
                });
            });

            const ecoToggle = document.getElementById('ecoSleepToggle');
            if (ecoToggle) {
                ecoToggle.addEventListener('change', (event) => {
                    const enabled = Boolean(event.currentTarget.checked);
                    if (AppState.power.ecoRevertTimer !== null) {
                        clearTimeout(AppState.power.ecoRevertTimer);
                        AppState.power.ecoRevertTimer = null;
                    }
                    if (!WsClient.sendCommand('set_eco_sleep', enabled)) {
                        event.currentTarget.checked = AppState.power.ecoSleep;
                        return;
                    }
                    AppState.power.ecoRevertTimer = setTimeout(() => {
                        AppState.power.ecoRevertTimer = null;
                        ecoToggle.checked = AppState.power.ecoSleep;
                    }, OPTIMISTIC_REVERT_MS);
                });
            }
            const clearLockoutBtn = document.getElementById('clearCrashLockoutBtn');
            if (clearLockoutBtn) {
                clearLockoutBtn.addEventListener('click', () => {
                    WsClient.sendCommand('clear_crash_lockout', 1);
                });
            }
        },

        render(power) {
            AppState.power.mode = Number(power.mode) || 0;
            AppState.power.state = Number(power.state) || 0;
            AppState.power.relayOn = Boolean(power.relay_on);
            AppState.power.vbusFault = Boolean(power.vbus_fault);
            AppState.power.crashLockout = Boolean(power.crash_lockout);
            if (typeof power.eco_sleep === 'boolean') {
                AppState.power.ecoSleep = power.eco_sleep;
            }
            if (AppState.power.ecoRevertTimer !== null) {
                clearTimeout(AppState.power.ecoRevertTimer);
                AppState.power.ecoRevertTimer = null;
            }
            AppState.power.ecoSleeping = Boolean(power.eco_sleeping);
            AppState.power.activeTriggerPreset = Number(power.active_trigger_preset) || 0;
            AppState.power.offDelayRemainingMs = Number(power.off_delay_remaining_ms) || 0;
            AppState.power.cooldownRemainingMs = Number(power.cooldown_remaining_ms) || 0;
            AppState.power.receivedAtMs = Date.now();

            document.querySelectorAll('[data-power-mode]').forEach((btn) => {
                const btnMode = parseInt(btn.getAttribute('data-power-mode'), 10);
                setPressedState(btn, btnMode === AppState.power.mode);
            });

            const ecoToggle = document.getElementById('ecoSleepToggle');
            if (ecoToggle) {
                ecoToggle.checked = AppState.power.ecoSleep;
            }

            const triggerEl = document.getElementById('triggerStatusBadge');
            triggerEl.textContent =
                AppState.power.activeTriggerPreset > 0
                    ? `12V Trigger: P${AppState.power.activeTriggerPreset}`
                    : '12V Trigger: Idle';

            this.syncCountdownTimer();
            this.renderStatusBadge();
            this.renderVbusFault();
            this.renderCrashLockout();
            OtaController.syncUi();
        },

        renderVbusFault() {
            const faultEl = document.getElementById('vbusFaultNotice');
            if (faultEl) {
                faultEl.hidden = !(AppState.wsConnected && AppState.power.vbusFault);
            }
        },

        renderCrashLockout() {
            const el = document.getElementById('crashLockoutNotice');
            if (el) {
                el.hidden = !(AppState.wsConnected && AppState.power.crashLockout);
            }
        },

        syncCountdownTimer() {
            const needsTick =
                AppState.wsConnected &&
                (AppState.power.state === POWER_STATE.COOLDOWN ||
                    AppState.power.state === POWER_STATE.SHUTTING_DOWN);

            if (needsTick && AppState.power.countdownInterval === null) {
                AppState.power.countdownInterval = setInterval(() => {
                    this.renderStatusBadge();
                }, 250);
            } else if (!needsTick && AppState.power.countdownInterval !== null) {
                clearInterval(AppState.power.countdownInterval);
                AppState.power.countdownInterval = null;
            }
        },

        stopCountdownTimer() {
            if (AppState.power.countdownInterval !== null) {
                clearInterval(AppState.power.countdownInterval);
                AppState.power.countdownInterval = null;
            }
        },

        setBadgeLabel(badgeEl, statusClass, mainText, timerText) {
            badgeEl.className = `status-badge ${statusClass}`;
            const textEl = document.getElementById('systemStatusText');
            const timerEl = document.getElementById('systemStatusTimer');
            if (textEl && timerEl) {
                if (textEl.textContent !== mainText) {
                    textEl.textContent = mainText;
                }
                const nextTimer = timerText || '';
                if (timerEl.textContent !== nextTimer) {
                    timerEl.textContent = nextTimer;
                }
            } else {
                badgeEl.textContent = timerText ? `${mainText}${timerText}` : mainText;
            }
        },

        renderStatusBadge() {
            const badgeEl = document.getElementById('systemStatusBadge');

            if (!AppState.wsConnected) {
                if (
                    AppState.power.ecoSleeping ||
                    (AppState.power.ecoSleep &&
                        AppState.power.state === POWER_STATE.OFF &&
                        AppState.power.mode === POWER_MODE.AUTO)
                ) {
                    this.setBadgeLabel(
                        badgeEl,
                        'status-standby',
                        'Eco Sleep — Waiting for 12V Trigger…',
                        ''
                    );
                } else {
                    this.setBadgeLabel(badgeEl, 'status-offline', 'Offline — Reconnecting…', '');
                }
                return;
            }

            const elapsedSinceRx = Math.max(0, Date.now() - AppState.power.receivedAtMs);

            switch (AppState.power.state) {
                case POWER_STATE.COOLDOWN: {
                    const remSec = Math.max(
                        0,
                        Math.ceil((AppState.power.cooldownRemainingMs - elapsedSinceRx) / 1000)
                    );
                    if (remSec > 0) {
                        this.setBadgeLabel(
                            badgeEl,
                            'status-pending',
                            'SMPS Cooldown',
                            ` (${remSec}s)`
                        );
                    } else {
                        this.setBadgeLabel(badgeEl, 'status-standby', 'Standby (Relay OFF)', '');
                    }
                    break;
                }
                case POWER_STATE.POWERING_ON:
                    this.setBadgeLabel(
                        badgeEl,
                        'status-pending',
                        'Powering On — Waiting for USB…',
                        ''
                    );
                    break;
                case POWER_STATE.SHUTTING_DOWN: {
                    const remSec = Math.max(
                        0,
                        Math.ceil((AppState.power.offDelayRemainingMs - elapsedSinceRx) / 1000)
                    );
                    this.setBadgeLabel(
                        badgeEl,
                        'status-pending',
                        'Auto-Off Delay',
                        ` (${remSec}s)`
                    );
                    break;
                }
                case POWER_STATE.ON:
                    if (AppState.usbConnected) {
                        this.setBadgeLabel(
                            badgeEl,
                            'status-online',
                            AppState.ampChannels > 0
                                ? `Amp Online (${AppState.ampChannels}-Ch)`
                                : 'Amp Online',
                            ''
                        );
                    } else {
                        this.setBadgeLabel(
                            badgeEl,
                            'status-pending',
                            'Relay ON — Waiting for USB…',
                            ''
                        );
                    }
                    break;
                case POWER_STATE.OFF:
                default:
                    if (AppState.usbConnected) {
                        this.setBadgeLabel(
                            badgeEl,
                            'status-online',
                            AppState.ampChannels > 0
                                ? `Amp Online (${AppState.ampChannels}-Ch USB)`
                                : 'Amp Online (USB)',
                            ''
                        );
                    } else {
                        this.setBadgeLabel(badgeEl, 'status-standby', 'Standby (Relay OFF)', '');
                    }
                    break;
            }
        },
    };

    /* ====================================================================== *
     * 4. Main Amplifier Controls & Safe Volume Handling                      *
     * ====================================================================== */

    const AmpControls = {
        init() {
            [1, 2, 3].forEach((preset) => {
                document.getElementById(`preset${preset}`).addEventListener('click', () => {
                    WsClient.sendCommand('set_preset', preset);
                });
                document.getElementById(`eqBtn${preset}`).addEventListener('click', (event) => {
                    const currentlyActive = event.currentTarget.classList.contains('active');
                    WsClient.sendCommand(`set_eq_p${preset}`, !currentlyActive);
                });
                document.getElementById(`firBtn${preset}`).addEventListener('click', (event) => {
                    if (!AppState.firCapable || !AppState.presetFirLoaded[preset - 1]) {
                        return;
                    }
                    const currentlyActive = event.currentTarget.classList.contains('active');
                    WsClient.sendCommand(`set_fir_p${preset}`, !currentlyActive);
                });
                document.getElementById(`source${preset}`).addEventListener('change', (event) => {
                    const idx = preset - 1;
                    const selectEl = event.currentTarget;
                    const source = parseInt(selectEl.value, 10);
                    if (AppState.sourceRevertTimers[idx] !== null) {
                        clearTimeout(AppState.sourceRevertTimers[idx]);
                        AppState.sourceRevertTimers[idx] = null;
                    }
                    if (!WsClient.sendCommand(`set_source_p${preset}`, source)) {
                        selectEl.value = String(AppState.presetSources[idx] || 0);
                        return;
                    }
                    AppState.sourceRevertTimers[idx] = setTimeout(() => {
                        AppState.sourceRevertTimers[idx] = null;
                        selectEl.value = String(AppState.presetSources[idx] || 0);
                    }, OPTIMISTIC_REVERT_MS);
                });
            });

            const slider = document.getElementById('volumeSlider');

            slider.addEventListener('pointerdown', () => {
                AppState.volume.isDragging = true;
                AppState.volume.pointerJustStarted = true;
            });

            const finishDrag = () => {
                if (!AppState.volume.isDragging) {
                    return;
                }
                AppState.volume.isDragging = false;
                AppState.volume.pointerJustStarted = false;
                AppState.volume.justFinishedDragAtMs = Date.now();
                this.armVolumeEchoWindow();
                this.flushVolumeSend(parseFloat(slider.value));
            };

            window.addEventListener('pointerup', finishDrag);
            window.addEventListener('pointercancel', finishDrag);
            slider.addEventListener('lostpointercapture', finishDrag);

            slider.addEventListener('input', () => {
                this.handleSliderInput();
            });

            slider.addEventListener('change', () => {
                AppState.volume.pointerJustStarted = false;
                if (Date.now() - AppState.volume.justFinishedDragAtMs < 80) {
                    return;
                }
                this.armVolumeEchoWindow();
                this.flushVolumeSend(parseFloat(slider.value));
            });

            document.getElementById('volDownBtn').addEventListener('click', () => {
                this.stepVolume(-VOLUME_STEP_DB);
            });
            document.getElementById('volUpBtn').addEventListener('click', () => {
                this.stepVolume(VOLUME_STEP_DB);
            });
            document.getElementById('muteBtn').addEventListener('click', (event) => {
                const currentlyMuted = event.currentTarget.classList.contains('active');
                WsClient.sendCommand('set_mute', !currentlyMuted);
            });
            document.getElementById('boostUnlockBtn').addEventListener('click', () => {
                this.toggleBoostUnlock();
            });
        },

        showClampHint(message) {
            const hintEl = document.getElementById('volumeClampNotice');
            hintEl.textContent = message;
            hintEl.hidden = false;
            if (AppState.volume.clampHintTimer !== null) {
                clearTimeout(AppState.volume.clampHintTimer);
            }
            AppState.volume.clampHintTimer = setTimeout(() => {
                hintEl.hidden = true;
                AppState.volume.clampHintTimer = null;
            }, 3000);
        },

        syncBoostUi() {
            const unlocked = AppState.volume.boostUnlocked;
            const slider = document.getElementById('volumeSlider');
            const boostBtn = document.getElementById('boostUnlockBtn');
            const maxStr = unlocked ? String(VOLUME_BOOST_MAX_DB) : String(VOLUME_SOFT_MAX_DB);

            slider.max = maxStr;
            slider.setAttribute('aria-valuemax', maxStr);
            slider.classList.toggle('boost-unlocked', unlocked);

            boostBtn.classList.toggle('boost-active', unlocked);
            boostBtn.setAttribute('aria-pressed', unlocked ? 'true' : 'false');
            boostBtn.textContent = unlocked
                ? 'Lock Volume Ceiling to 0 dB (+18 dB Boost Active)'
                : 'Unlock +18 dB Boost (0 dB Cap Active)';
        },

        armVolumeEchoWindow() {
            AppState.volume.ignoreEchoUntilMs = Date.now() + VOLUME_ECHO_SETTLE_MS;
            if (AppState.volume.echoSyncTimer !== null) {
                clearTimeout(AppState.volume.echoSyncTimer);
            }
            AppState.volume.echoSyncTimer = setTimeout(() => {
                AppState.volume.echoSyncTimer = null;
                if (
                    !AppState.volume.isDragging &&
                    AppState.usbConnected &&
                    typeof AppState.volume.lastServerDb === 'number' &&
                    Date.now() >= AppState.volume.ignoreEchoUntilMs
                ) {
                    this.renderVolumeValue(AppState.volume.lastServerDb);
                }
            }, VOLUME_ECHO_SETTLE_MS + 25);
        },

        toggleBoostUnlock() {
            AppState.volume.boostUnlocked = !AppState.volume.boostUnlocked;
            if (!AppState.volume.boostUnlocked && AppState.volume.currentDb > VOLUME_SOFT_MAX_DB) {
                AppState.volume.currentDb = VOLUME_SOFT_MAX_DB;
                this.armVolumeEchoWindow();
                WsClient.sendCommand('set_volume', VOLUME_SOFT_MAX_DB);
            }
            this.syncBoostUi();
            this.renderVolumeValue(AppState.volume.currentDb);
        },

        renderVolumeValue(db) {
            const slider = document.getElementById('volumeSlider');
            const label = document.getElementById('volumeValue');
            const clamped = clampVolume(db, AppState.volume.boostUnlocked);

            AppState.volume.currentDb = clamped;
            slider.value = String(clamped);
            slider.setAttribute('aria-valuenow', String(clamped));
            slider.setAttribute('aria-valuetext', formatDb(clamped));

            label.textContent = AppState.hasSyncedVolume ? formatDb(clamped) : '--.- dB';
            label.classList.toggle('volume-positive', AppState.hasSyncedVolume && clamped > 0);
        },

        handleSliderInput() {
            const slider = document.getElementById('volumeSlider');
            let requestedDb = clampVolume(parseFloat(slider.value), AppState.volume.boostUnlocked);

            /* Guard against accidental upward track-tap or vertical scroll jumps */
            if (
                AppState.volume.pointerJustStarted &&
                AppState.hasSyncedVolume &&
                requestedDb - AppState.volume.currentDb > VOLUME_MAX_TAP_JUMP_DB
            ) {
                requestedDb = clampVolume(
                    AppState.volume.currentDb + VOLUME_MAX_TAP_JUMP_DB,
                    AppState.volume.boostUnlocked
                );
                this.showClampHint(
                    `Tap jump limited to +${VOLUME_MAX_TAP_JUMP_DB.toFixed(0)} dB for speaker safety. Drag thumb to raise further.`
                );
            }
            AppState.volume.pointerJustStarted = false;

            AppState.hasSyncedVolume = true;
            this.renderVolumeValue(requestedDb);
            this.scheduleThrottledVolumeSend(requestedDb);
        },

        stepVolume(deltaDb) {
            if (!AppState.hasSyncedVolume) {
                return;
            }
            const rawTarget = AppState.volume.currentDb + deltaDb;
            if (!AppState.volume.boostUnlocked && deltaDb > 0 && rawTarget > VOLUME_SOFT_MAX_DB) {
                this.showClampHint('0.0 dB ceiling active. Unlock +18 dB Boost to raise above 0 dB.');
            }
            const nextDb = clampVolume(rawTarget, AppState.volume.boostUnlocked);
            this.renderVolumeValue(nextDb);
            this.armVolumeEchoWindow();
            this.flushVolumeSend(nextDb);
        },

        scheduleThrottledVolumeSend(db) {
            AppState.volume.pendingSendDb = db;
            this.armVolumeEchoWindow();
            if (AppState.volume.throttleTimer !== null) {
                return;
            }
            WsClient.sendCommand('set_volume', AppState.volume.pendingSendDb);
            AppState.volume.pendingSendDb = null;
            AppState.volume.throttleTimer = setTimeout(() => {
                AppState.volume.throttleTimer = null;
                if (AppState.volume.pendingSendDb !== null) {
                    const trailingDb = AppState.volume.pendingSendDb;
                    AppState.volume.pendingSendDb = null;
                    this.armVolumeEchoWindow();
                    WsClient.sendCommand('set_volume', trailingDb);
                }
            }, VOLUME_THROTTLE_MS);
        },

        flushVolumeSend(db) {
            const safeDb = clampVolume(db, AppState.volume.boostUnlocked);
            if (AppState.volume.throttleTimer !== null) {
                clearTimeout(AppState.volume.throttleTimer);
                AppState.volume.throttleTimer = null;
            }
            AppState.volume.pendingSendDb = null;
            WsClient.sendCommand('set_volume', safeDb);
        },

        getScanLabel(source) {
            return SCAN_SOURCE_LABELS[source] || 'Scan';
        },

        countBits3(mask) {
            const m = Number(mask) & 0x07;
            return (m & 1) + ((m >> 1) & 1) + ((m >> 2) & 1);
        },

        formatChannelList(mask) {
            const m = Number(mask) & 0x07;
            const names = [];
            for (let ch = 0; ch < 3; ch++) {
                if ((m & (1 << ch)) !== 0) {
                    names.push(`Ch${ch + 1}`);
                }
            }
            return names.join(', ');
        },

        describePresetFir(presetNum, firCapable, loaded, isOn, mode, loadedMask, enabledMask) {
            if (!firCapable) {
                return {
                    text: 'FIR',
                    empty: true,
                    detail: `Preset ${presetNum} FIR: Not supported by DSP firmware`,
                };
            }
            if (!loaded) {
                return {
                    text: 'FIR',
                    empty: true,
                    detail: `Preset ${presetNum} FIR: No FIR filter loaded`,
                };
            }
            if (mode === FIR_MODE.OUTPUT) {
                const ldCount = this.countBits3(loadedMask);
                const enCount = this.countBits3(enabledMask);
                const ldNames = this.formatChannelList(loadedMask);
                const enNames = this.formatChannelList(enabledMask);
                const partial = enCount > 0 && enCount < ldCount;
                const text = partial ? `FIR ${enCount}/${ldCount}` : 'FIR';
                let statusText;
                if (enCount === 0) {
                    statusText = `Output FIR bypassed (loaded on ${ldNames})`;
                } else if (partial) {
                    statusText = `Output FIR active on ${enNames} (loaded on ${ldNames})`;
                } else {
                    statusText = `Output FIR enabled (${ldNames})`;
                }
                return {
                    text,
                    empty: false,
                    detail: `Preset ${presetNum} FIR: ${statusText}`,
                };
            }
            return {
                text: 'FIR',
                empty: false,
                detail: `Preset ${presetNum} FIR: Input FIR ${isOn ? 'enabled' : 'bypassed'}`,
            };
        },

        resetFirButton(presetNum, labelText) {
            const firBtn = document.getElementById(`firBtn${presetNum}`);
            if (!firBtn) {
                return;
            }
            setPressedState(firBtn, false);
            firBtn.textContent = 'FIR';
            firBtn.classList.remove('fir-empty');
            firBtn.title = labelText;
            firBtn.setAttribute('aria-label', labelText);
        },

        syncSourceSelectOptions(selectEl, allowedMask, currentPresetSource) {
            let effectiveMask = (Number(allowedMask) & 0xFF) || SOURCE_MASK_ALL;
            if (currentPresetSource >= 0 && currentPresetSource <= 7) {
                effectiveMask |= 1 << currentPresetSource;
            }
            const maskKey = String(effectiveMask);
            if (selectEl.dataset.sourceMask === maskKey) {
                return;
            }
            selectEl.textContent = '';
            ALL_SOURCES.forEach((src) => {
                if ((effectiveMask & (1 << src.value)) !== 0) {
                    const opt = document.createElement('option');
                    opt.value = String(src.value);
                    opt.textContent = src.label;
                    selectEl.appendChild(opt);
                }
            });
            selectEl.dataset.sourceMask = maskKey;
        },

        renderTelemetry(amp, isMasked) {
            const tempsEl = document.getElementById('deviceTemps');
            const healthEl = document.getElementById('dspHealth');
            if (!tempsEl || !healthEl) {
                return;
            }
            healthEl.classList.remove('health-ok', 'health-warn', 'health-fault');

            if (!AppState.usbConnected) {
                tempsEl.textContent = '--';
                healthEl.textContent = '--';
                return;
            }

            const faultActive = Boolean(amp.fault_active);
            const faultFlags = Number(amp.fault_flags) || 0;
            let faultLabel = 'FAULT';
            if ((faultFlags & 0x02) !== 0) {
                faultLabel = 'FAULT (Thermal Shutdown)';
            } else if ((faultFlags & 0x18) !== 0) {
                faultLabel = 'FAULT (Amp Protection)';
            } else if ((faultFlags & 0x01) !== 0) {
                faultLabel = 'Overtemp Warning';
            }

            if (isMasked) {
                tempsEl.textContent = 'Hidden (Blind Test)';
                if (faultActive) {
                    healthEl.textContent = faultLabel;
                    healthEl.classList.add(
                        (faultFlags & 0x1A) !== 0 ? 'health-fault' : 'health-warn'
                    );
                } else {
                    healthEl.textContent = 'Hidden (Blind Test)';
                }
                return;
            }

            if (typeof amp.amp_temp_c === 'number') {
                if (
                    AppState.ampChannels === 1 &&
                    (typeof amp.psu_temp_c !== 'number' || amp.amp_temp_c === amp.psu_temp_c)
                ) {
                    tempsEl.textContent = `${amp.amp_temp_c} \u00B0C`;
                } else if (typeof amp.psu_temp_c === 'number') {
                    tempsEl.textContent = `Amp ${amp.amp_temp_c} \u00B0C \u00B7 PSU ${amp.psu_temp_c} \u00B0C`;
                } else {
                    tempsEl.textContent = `${amp.amp_temp_c} \u00B0C`;
                }
            } else {
                tempsEl.textContent = '--';
            }

            const parts = [];
            if (faultActive) {
                parts.push(faultLabel);
                healthEl.classList.add((faultFlags & 0x1A) !== 0 ? 'health-fault' : 'health-warn');
            } else if (amp.clip_active && amp.thermal_dim) {
                parts.push('Clipping!', 'Thermal -6 dB');
                healthEl.classList.add('health-warn');
            } else if (amp.clip_active) {
                parts.push('Clipping!');
                healthEl.classList.add('health-warn');
            } else if (amp.thermal_dim) {
                parts.push('Thermal -6 dB');
                healthEl.classList.add('health-warn');
            } else {
                parts.push('OK');
                healthEl.classList.add('health-ok');
            }

            const srKhz = Number(amp.sample_rate_khz) || 0;
            if (srKhz > 0) {
                parts.push(`${srKhz.toFixed(1)} kHz`);
            }
            healthEl.textContent = parts.join(' \u00B7 ');
        },

        render(amp) {
            const usbOpen =
                typeof amp.usb_connected === 'boolean'
                    ? amp.usb_connected
                    : Boolean(amp.preset && amp.preset > 0);
            const stateValid = amp.has_valid_state !== false;
            AppState.usbConnected = Boolean(usbOpen && stateValid);
            AppState.firCapable = amp.fir_capable !== false;
            AppState.ampChannels = AppState.usbConnected ? Number(amp.amp_channels) || 0 : 0;
            AppState.supportedSourcesMask =
                AppState.usbConnected && Number(amp.supported_sources) > 0
                    ? Number(amp.supported_sources) & 0xFF
                    : SOURCE_MASK_ALL;

            const isMasked = AppState.usbConnected && typeof amp.preset !== 'number';
            AppState.isIdentityMasked = isMasked;
            const nameEl = document.getElementById('deviceName');
            const codeEl = document.getElementById('productCode');
            const fwEl = document.getElementById('fwVersion');
            const filterEl = document.getElementById('filterName');

            if (!AppState.usbConnected) {
                AppState.currentPreset = 0;
                AppState.presetOffsetsDb = [0, 0, 0];
                AppState.presetFirLoaded = [false, false, false];
                AppState.presetFirOn = [false, false, false];
                nameEl.textContent = '--';
                codeEl.textContent = '--';
                fwEl.textContent = '--';
                filterEl.textContent =
                    usbOpen || AppState.power.relayOn ? 'Waiting for DSP…' : '--';
                [1, 2, 3].forEach((preset) => {
                    const pBtn = document.getElementById(`preset${preset}`);
                    setPressedState(pBtn, false);
                    pBtn.removeAttribute('title');
                    setPressedState(document.getElementById(`eqBtn${preset}`), false);
                    this.resetFirButton(preset, `Preset ${preset} FIR`);
                });
                this.renderTelemetry(amp, false);
            } else if (isMasked) {
                AppState.currentPreset = 0;
                nameEl.textContent = amp.device_name || '--';
                codeEl.textContent = amp.product_code || '--';
                fwEl.textContent = amp.fw_version || '--';
                filterEl.textContent = 'Hidden (Blind Test)';
                [1, 2, 3].forEach((preset) => {
                    const pBtn = document.getElementById(`preset${preset}`);
                    setPressedState(pBtn, false);
                    pBtn.removeAttribute('title');
                    setPressedState(document.getElementById(`eqBtn${preset}`), false);
                    this.resetFirButton(preset, `Preset ${preset} FIR (hidden during blind test)`);
                });
                this.renderTelemetry(amp, true);
            } else {
                AppState.currentPreset = Number(amp.preset) || 0;
                nameEl.textContent = amp.device_name || '--';
                codeEl.textContent = amp.product_code || '--';
                fwEl.textContent = amp.fw_version || '--';
                filterEl.textContent = amp.filter_name ? amp.filter_name : 'Connected';

                for (let i = 0; i < 3; i++) {
                    const presetNum = i + 1;
                    const pBtn = document.getElementById(`preset${presetNum}`);
                    setPressedState(pBtn, AppState.currentPreset === presetNum);
                    const offDb = Array.isArray(amp.preset_offset_db)
                        ? Number(amp.preset_offset_db[i]) || 0
                        : 0;
                    AppState.presetOffsetsDb[i] = offDb;
                    if (Math.abs(offDb) >= 0.01) {
                        pBtn.title = `Preset ${presetNum} (HFD gain offset: ${formatSignedDb(offDb)})`;
                    } else {
                        pBtn.removeAttribute('title');
                    }

                    setPressedState(
                        document.getElementById(`eqBtn${presetNum}`),
                        Boolean(amp.eq_on && amp.eq_on[i])
                    );

                    const firLoaded =
                        AppState.firCapable && Boolean(amp.fir_loaded && amp.fir_loaded[i]);
                    const firOn = firLoaded && Boolean(amp.fir_on && amp.fir_on[i]);
                    const firMode =
                        Array.isArray(amp.fir_mode) ? Number(amp.fir_mode[i]) || 0 : FIR_MODE.INPUT;
                    const firLdMask =
                        Array.isArray(amp.fir_loaded_mask)
                            ? Number(amp.fir_loaded_mask[i]) || 0
                            : firLoaded
                              ? 1
                              : 0;
                    const firEnMask =
                        Array.isArray(amp.fir_enabled_mask)
                            ? Number(amp.fir_enabled_mask[i]) || 0
                            : firOn
                              ? firLdMask
                              : 0;

                    AppState.presetFirLoaded[i] = firLoaded;
                    AppState.presetFirOn[i] = firOn;

                    const firBtn = document.getElementById(`firBtn${presetNum}`);
                    if (firBtn) {
                        const desc = this.describePresetFir(
                            presetNum,
                            AppState.firCapable,
                            firLoaded,
                            firOn,
                            firMode,
                            firLdMask,
                            firEnMask
                        );
                        setPressedState(firBtn, firOn);
                        firBtn.textContent = desc.text;
                        firBtn.classList.toggle('fir-empty', desc.empty);
                        firBtn.title = desc.detail;
                        firBtn.setAttribute('aria-label', desc.detail);
                    }

                    const sourceSelect = document.getElementById(`source${presetNum}`);
                    if (Array.isArray(amp.preset_source)) {
                        if (AppState.sourceRevertTimers[i] !== null) {
                            clearTimeout(AppState.sourceRevertTimers[i]);
                            AppState.sourceRevertTimers[i] = null;
                        }
                        AppState.presetSources[i] = Number(amp.preset_source[i]) || 0;
                        this.syncSourceSelectOptions(
                            sourceSelect,
                            AppState.supportedSourcesMask,
                            AppState.presetSources[i]
                        );
                        sourceSelect.value = String(AppState.presetSources[i]);
                        const detectedSource =
                            AppState.presetSources[i] === 0 && AppState.currentPreset === presetNum
                                ? amp.current_source
                                : 0;
                        const scanOpt = sourceSelect.querySelector('option[value="0"]');
                        if (scanOpt) {
                            const scanLbl = this.getScanLabel(detectedSource);
                            scanOpt.label = scanLbl;
                            scanOpt.textContent = scanLbl;
                        }
                    }
                }
                this.renderTelemetry(amp, false);
                if (AppState.activeView === 'abControlView') {
                    BlindTestController.updateSetupSourceHint(
                        'abPresetA',
                        'abPresetB',
                        'abSetupWarning'
                    );
                } else if (AppState.activeView === 'abxControlView') {
                    BlindTestController.updateSetupSourceHint(
                        'abxPresetA',
                        'abxPresetB',
                        'abxSetupWarning'
                    );
                }
            }

            setPressedState(document.getElementById('muteBtn'), Boolean(amp.is_muted));

            if (AppState.usbConnected && typeof amp.volume_db === 'number') {
                AppState.hasSyncedVolume = true;
                AppState.volume.lastServerDb = amp.volume_db;
                if (amp.volume_db > VOLUME_SOFT_MAX_DB && !AppState.volume.boostUnlocked) {
                    AppState.volume.boostUnlocked = true;
                    this.syncBoostUi();
                }

                const now = Date.now();
                if (!AppState.volume.isDragging && now >= AppState.volume.ignoreEchoUntilMs) {
                    this.renderVolumeValue(amp.volume_db);
                }
            } else if (!AppState.usbConnected) {
                AppState.hasSyncedVolume = false;
                AppState.volume.lastServerDb = null;
                document.getElementById('volumeValue').textContent = '--.- dB';
                document.getElementById('volumeValue').classList.remove('volume-positive');
            }

            PowerControls.renderStatusBadge();
        },
    };

    /* ====================================================================== *
     * 5. Server-Driven Blind A/B & ABX Test Controller                       *
     * ====================================================================== */

    const BlindTestController = {
        init() {
            document.getElementById('openAbViewBtn').addEventListener('click', () => {
                this.clearValidation('abValidationMsg');
                Router.switchView('abControlView');
            });
            document.getElementById('openAbxViewBtn').addEventListener('click', () => {
                this.clearValidation('abxValidationMsg');
                Router.switchView('abxControlView');
            });

            /* Blind A/B bindings */
            document.getElementById('abPresetA').addEventListener('change', () => {
                this.sanitizePresetSelection('abPresetA', 'abPresetB');
                this.updateSetupSourceHint('abPresetA', 'abPresetB', 'abSetupWarning');
            });
            document.getElementById('abPresetB').addEventListener('change', () => {
                this.sanitizePresetSelection('abPresetB', 'abPresetA');
                this.updateSetupSourceHint('abPresetA', 'abPresetB', 'abSetupWarning');
            });
            document.getElementById('ab_mute').addEventListener('change', () => {
                this.updateSetupSourceHint('abPresetA', 'abPresetB', 'abSetupWarning');
            });
            document.getElementById('startAbBtn').addEventListener('click', () => {
                this.startAbTest();
            });
            document.getElementById('abSetupBackBtn').addEventListener('click', () => {
                this.exitTestMode();
            });
            document.getElementById('abLikeBtn').addEventListener('click', () => {
                if (WsClient.sendCommand('ab_like', 0) && AppState.isUnmutedAbRunning) {
                    const btn = document.getElementById('abLikeBtn');
                    btn.textContent = 'Vote Recorded \u2713';
                    if (AppState.ab.likeTapTimer !== null) {
                        clearTimeout(AppState.ab.likeTapTimer);
                    }
                    AppState.ab.likeTapTimer = setTimeout(() => {
                        AppState.ab.likeTapTimer = null;
                        if (AppState.isUnmutedAbRunning) {
                            btn.textContent = 'I like this one!';
                        }
                    }, 1000);
                }
            });
            document.getElementById('stopAbBtn').addEventListener('click', () => {
                this.stopActiveTest();
            });
            document.getElementById('resetAbBtn').addEventListener('click', () => {
                WsClient.sendCommand('reset_test', 0);
                Router.switchView('abControlView');
            });
            document.getElementById('abResultsBackBtn').addEventListener('click', () => {
                this.exitTestMode();
            });

            /* Blind ABX bindings */
            document.getElementById('abxPresetA').addEventListener('change', () => {
                this.sanitizePresetSelection('abxPresetA', 'abxPresetB');
                this.updateSetupSourceHint('abxPresetA', 'abxPresetB', 'abxSetupWarning');
            });
            document.getElementById('abxPresetB').addEventListener('change', () => {
                this.sanitizePresetSelection('abxPresetB', 'abxPresetA');
                this.updateSetupSourceHint('abxPresetA', 'abxPresetB', 'abxSetupWarning');
            });
            document.getElementById('abx_mute').addEventListener('change', () => {
                this.updateSetupSourceHint('abxPresetA', 'abxPresetB', 'abxSetupWarning');
            });
            document.getElementById('startAbxBtn').addEventListener('click', () => {
                this.startAbxTest();
            });
            document.getElementById('abxSetupBackBtn').addEventListener('click', () => {
                this.exitTestMode();
            });

            ['abxPresetABtn', 'abxPresetBBtn', 'abxPresetXBtn'].forEach((btnId) => {
                document.getElementById(btnId).addEventListener('click', (event) => {
                    const slot = parseInt(event.currentTarget.getAttribute('data-slot'), 10);
                    WsClient.sendCommand('abx_select_slot', slot);
                });
            });

            document.getElementById('abxGuessABtn').addEventListener('click', () => {
                WsClient.sendCommand('abx_guess', true);
            });
            document.getElementById('abxGuessBBtn').addEventListener('click', () => {
                WsClient.sendCommand('abx_guess', false);
            });
            document.getElementById('stopAbxBtn').addEventListener('click', () => {
                this.stopActiveTest();
            });
            document.getElementById('resetAbxBtn').addEventListener('click', () => {
                WsClient.sendCommand('reset_test', 0);
                Router.switchView('abxControlView');
            });
            document.getElementById('abxResultsBackBtn').addEventListener('click', () => {
                this.exitTestMode();
            });
        },

        sanitizePresetSelection(changedId, otherId) {
            const selectedVal = parseInt(document.getElementById(changedId).value, 10);
            const otherEl = document.getElementById(otherId);
            const otherVal = parseInt(otherEl.value, 10);
            if (selectedVal === otherVal) {
                otherEl.value = String([1, 2, 3].find((val) => val !== selectedVal));
            }
        },

        updateSetupSourceHint(presetAId, presetBId, warningElId) {
            const pA = parseInt(document.getElementById(presetAId).value, 10);
            const pB = parseInt(document.getElementById(presetBId).value, 10);
            const srcA = AppState.presetSources[pA - 1];
            const srcB = AppState.presetSources[pB - 1];
            const firA = Boolean(AppState.presetFirOn[pA - 1]);
            const firB = Boolean(AppState.presetFirOn[pB - 1]);
            const muteEl = document.getElementById(
                presetAId === 'abPresetA' ? 'ab_mute' : 'abx_mute'
            );
            const muteChecked = muteEl ? muteEl.checked : true;
            const warnEl = document.getElementById(warningElId);

            if (!AppState.usbConnected) {
                warnEl.hidden = true;
                return;
            }

            const warnings = [];
            if (srcA !== undefined && srcB !== undefined && srcA !== srcB) {
                warnings.push(
                    `Preset ${pA} (${SOURCE_NAMES[srcA] || srcA}) and Preset ${pB} (${SOURCE_NAMES[srcB] || srcB}) use different input sources.`
                );
            }
            const offA = Number(AppState.presetOffsetsDb[pA - 1]) || 0;
            const offB = Number(AppState.presetOffsetsDb[pB - 1]) || 0;
            if (Math.abs(offA - offB) >= 0.01) {
                warnings.push(
                    `Preset ${pA} (${formatSignedDb(offA)}) and Preset ${pB} (${formatSignedDb(offB)}) have unequal HFD gain offsets (${formatSignedDb(offA - offB)} difference).`
                );
            }
            if (firA !== firB && !muteChecked) {
                warnings.push(
                    `Preset ${pA} (FIR ${firA ? 'on' : 'off'}) and Preset ${pB} (FIR ${firB ? 'on' : 'off'}) differ in FIR state; enable 'Mute during switching' to mask DSP reload cues.`
                );
            }

            if (warnings.length > 0) {
                warnEl.textContent = `Warning: ${warnings.join(' ')}`;
                warnEl.hidden = false;
            } else {
                warnEl.hidden = true;
            }
        },

        showValidation(elId, msg) {
            const el = document.getElementById(elId);
            el.textContent = msg;
            el.hidden = false;
        },

        clearValidation(elId) {
            const el = document.getElementById(elId);
            el.textContent = '';
            el.hidden = true;
        },

        /* --- Guarded Non-Resetting A/B Elapsed Stopwatch --- */

        ensureTimerRunning(serverElapsedMs) {
            const timerEl = document.getElementById('timer');
            if (typeof serverElapsedMs === 'number' && serverElapsedMs >= 0) {
                AppState.ab.startTimeMs = Date.now() - serverElapsedMs;
                timerEl.textContent = formatDurationMs(serverElapsedMs);
            } else if (AppState.ab.timerInterval === null) {
                AppState.ab.startTimeMs = Date.now();
                timerEl.textContent = '00:00';
            }

            if (AppState.ab.timerInterval === null) {
                AppState.ab.timerInterval = setInterval(() => {
                    const elapsed = Date.now() - AppState.ab.startTimeMs;
                    timerEl.textContent = formatDurationMs(elapsed);
                }, 1000);
            }
        },

        stopTimer() {
            if (AppState.ab.timerInterval !== null) {
                clearInterval(AppState.ab.timerInterval);
                AppState.ab.timerInterval = null;
            }
            if (AppState.ab.likeTapTimer !== null) {
                clearTimeout(AppState.ab.likeTapTimer);
                AppState.ab.likeTapTimer = null;
            }
        },

        /* --- Outbound Test Actions --- */

        startAbTest() {
            const presetA = parseInt(document.getElementById('abPresetA').value, 10);
            const presetB = parseInt(document.getElementById('abPresetB').value, 10);
            const minTime = Number(document.getElementById('minTime').value);
            const maxTime = Number(document.getElementById('maxTime').value);
            const muteOnSwitch = document.getElementById('ab_mute').checked;

            if (
                !Number.isInteger(minTime) ||
                !Number.isInteger(maxTime) ||
                minTime < 1 ||
                maxTime <= minTime ||
                maxTime > 3600
            ) {
                this.showValidation(
                    'abValidationMsg',
                    'Enter whole seconds with 1 <= Min. Time < Max. Time <= 3600.'
                );
                return;
            }
            if (presetA === presetB) {
                this.showValidation('abValidationMsg', 'Preset A and Preset B must differ.');
                return;
            }

            this.clearValidation('abValidationMsg');
            WsClient.sendCommand('start_test', {
                preset_a: presetA,
                preset_b: presetB,
                min_time: minTime,
                max_time: maxTime,
                mute_on_switch: muteOnSwitch,
            });
        },

        startAbxTest() {
            const presetA = parseInt(document.getElementById('abxPresetA').value, 10);
            const presetB = parseInt(document.getElementById('abxPresetB').value, 10);
            const trials = Number(document.getElementById('abxTrials').value);

            if (!Number.isInteger(trials) || trials < 5 || trials > 100) {
                this.showValidation(
                    'abxValidationMsg',
                    'Trials must be a whole number between 5 and 100.'
                );
                return;
            }
            if (presetA === presetB) {
                this.showValidation('abxValidationMsg', 'Preset A and Preset B must differ.');
                return;
            }

            this.clearValidation('abxValidationMsg');
            WsClient.sendCommand('start_abx', {
                preset_a: presetA,
                preset_b: presetB,
                trials,
                mute_on_switch: true,
            });
        },

        stopActiveTest() {
            this.stopTimer();
            if (!WsClient.sendCommand('stop_test', 0)) {
                AppState.serverTestMode = BLIND_MODE.NONE;
                AppState.isTestSwitching = false;
                Router.switchView('mainControlView');
            }
        },

        exitTestMode() {
            this.stopTimer();
            AppState.serverTestMode = BLIND_MODE.NONE;
            AppState.prevBlindTest = {
                mode: BLIND_MODE.NONE,
                isRunning: false,
                isFinished: false,
            };
            AppState.isTestSwitching = false;
            WsClient.sendCommand('disable_test_mode', 0);
            Router.switchView('mainControlView');
        },

        /* --- Server Blind State Rendering --- */

        handleMissingServerTest() {
            AppState.prevBlindTest = {
                mode: BLIND_MODE.NONE,
                isRunning: false,
                isFinished: false,
            };
            if (AppState.serverTestMode !== BLIND_MODE.NONE) {
                AppState.serverTestMode = BLIND_MODE.NONE;
                AppState.isTestSwitching = false;
                AppState.isSegmentLiked = false;
                AppState.isUnmutedAbRunning = false;
                this.stopTimer();
                if (
                    AppState.activeView !== 'abControlView' &&
                    AppState.activeView !== 'abxControlView' &&
                    AppState.activeView !== 'otaView' &&
                    AppState.activeView !== 'diagView' &&
                    AppState.activeView !== 'webhookView'
                ) {
                    Router.switchView('mainControlView');
                }
            }
        },

        renderStatus(bt) {
            const mode = Number(bt.mode) || BLIND_MODE.NONE;
            if (mode === BLIND_MODE.NONE) {
                this.handleMissingServerTest();
                return;
            }

            const isRunning = Boolean(bt.is_running);
            const isFinished = Boolean(bt.is_finished);
            const prev = AppState.prevBlindTest;
            const stateChanged =
                prev.mode !== mode ||
                prev.isRunning !== isRunning ||
                prev.isFinished !== isFinished;
            AppState.prevBlindTest = { mode, isRunning, isFinished };

            AppState.serverTestMode = mode;
            AppState.isTestSwitching = Boolean(isRunning && bt.is_switching);

            const otaBusy = OtaController.isUploading || OtaController.awaitingReboot;
            const navPolicy = {
                canAutoSwitchRunning: !otaBusy,
                canAutoSwitchIdle:
                    stateChanged &&
                    !otaBusy &&
                    AppState.activeView !== 'otaView' &&
                    AppState.activeView !== 'diagView' &&
                    AppState.activeView !== 'webhookView',
            };

            if (mode === BLIND_MODE.AB) {
                this.renderAb(bt, navPolicy);
            } else if (mode === BLIND_MODE.ABX) {
                this.renderAbx(bt, navPolicy);
            }
        },

        renderAb(bt, navPolicy) {
            if (bt.preset_a) {
                document.getElementById('resultPresetA').textContent = String(bt.preset_a);
            }
            if (bt.preset_b) {
                document.getElementById('resultPresetB').textContent = String(bt.preset_b);
            }

            if (bt.is_running) {
                if (navPolicy.canAutoSwitchRunning) {
                    Router.switchView('abActiveView');
                }
                this.ensureTimerRunning(bt.elapsed_ms);

                const unmutedMode = bt.mute_on_switch === false;
                AppState.isUnmutedAbRunning = unmutedMode;
                AppState.isSegmentLiked = Boolean(!unmutedMode && bt.segment_liked);

                document.getElementById('abSwitchStatus').textContent = bt.is_switching
                    ? 'Switching…'
                    : 'Listening';
                const likesTotal = Number(bt.likes_total);
                document.getElementById('abLikesTotal').textContent =
                    likesTotal < 0 ? 'Hidden until end' : String(likesTotal || 0);

                const likeBtn = document.getElementById('abLikeBtn');
                if (AppState.isSegmentLiked) {
                    likeBtn.textContent = 'Vote Recorded \u2713';
                } else if (AppState.ab.likeTapTimer === null) {
                    likeBtn.textContent = 'I like this one!';
                }
                return;
            }

            AppState.isSegmentLiked = false;
            AppState.isUnmutedAbRunning = false;
            document.getElementById('abLikeBtn').textContent = 'I like this one!';
            this.stopTimer();

            if (bt.is_finished) {
                const likesA = Number(bt.likes_a) || 0;
                const likesB = Number(bt.likes_b) || 0;
                const expAMs = Number(bt.exposure_a_ms) || 0;
                const expBMs = Number(bt.exposure_b_ms) || 0;

                document.getElementById('likesA').textContent = this.formatLikesMetric(
                    likesA,
                    expAMs
                );
                document.getElementById('likesB').textContent = this.formatLikesMetric(
                    likesB,
                    expBMs
                );
                document.getElementById('exposureA').textContent = formatDurationMs(expAMs);
                document.getElementById('exposureB').textContent = formatDurationMs(expBMs);

                if (navPolicy.canAutoSwitchIdle) {
                    Router.switchView('abResultsView');
                }
            } else if (navPolicy.canAutoSwitchIdle) {
                Router.switchView('abControlView');
            }
        },

        formatLikesMetric(likes, exposureMs) {
            if (exposureMs >= 5000) {
                const perMin = (likes / (exposureMs / 60000)).toFixed(1);
                return `${likes} (${perMin}/min)`;
            }
            return String(likes);
        },

        renderAbx(bt, navPolicy) {
            const totalTrials = Number(bt.total_trials) || 0;
            const currentTrial = Number(bt.current_trial) || 1;
            const completedTrials = Number(bt.completed_trials) || 0;

            if (bt.is_running) {
                if (navPolicy.canAutoSwitchRunning) {
                    Router.switchView('abxActiveView');
                }

                document.getElementById('abxIteration').textContent = String(
                    Math.min(Math.max(1, currentTrial), Math.max(1, totalTrials))
                );
                document.getElementById('abxOverallTrials').textContent = String(totalTrials);

                const slotNames = {
                    [ABX_SLOT.A]: 'A',
                    [ABX_SLOT.B]: 'B',
                    [ABX_SLOT.X]: 'X',
                };
                const activeSlot = Number(bt.active_slot);
                const slotLabel = slotNames[activeSlot] || 'A';

                document.getElementById('abxSwitchStatus').textContent = bt.is_switching
                    ? `Switching to ${slotLabel}…`
                    : `Listening to ${slotLabel}`;

                setPressedState(
                    document.getElementById('abxPresetABtn'),
                    activeSlot === ABX_SLOT.A
                );
                setPressedState(
                    document.getElementById('abxPresetBBtn'),
                    activeSlot === ABX_SLOT.B
                );
                setPressedState(
                    document.getElementById('abxPresetXBtn'),
                    activeSlot === ABX_SLOT.X
                );
                return;
            }

            if (bt.is_finished) {
                document.getElementById('abxResultPresetA').textContent = String(bt.preset_a || 1);
                document.getElementById('abxResultPresetB').textContent = String(bt.preset_b || 2);
                document.getElementById('abxResultTrials').textContent =
                    totalTrials > 0 && completedTrials < totalTrials
                        ? `${completedTrials} / ${totalTrials}`
                        : String(completedTrials);
                document.getElementById('abxResultCorrect').textContent = String(
                    Number(bt.correct_guesses) || 0
                );

                const pValueEl = document.getElementById('abxResultPValue');
                const interpretationEl = document.getElementById('interpretation');
                const pVal = typeof bt.p_value === 'number' ? bt.p_value : NaN;
                const alpha = 0.05;

                if (completedTrials <= 0) {
                    pValueEl.textContent = 'N/A';
                    pValueEl.classList.remove('abx-success', 'abx-fail');
                    interpretationEl.textContent = 'Test ended before any trials were completed.';
                } else if (
                    (totalTrials > 0 && completedTrials < totalTrials) ||
                    !Number.isFinite(pVal)
                ) {
                    pValueEl.textContent = 'Omitted (Ended Early)';
                    pValueEl.classList.remove('abx-success', 'abx-fail');
                    interpretationEl.textContent =
                        `Test stopped early (${completedTrials} of ${totalTrials} trials completed) — p-value omitted to prevent optional-stopping bias.`;
                } else {
                    pValueEl.textContent = pVal.toFixed(4);
                    const pct = (pVal * 100).toFixed(2);
                    if (pVal <= alpha) {
                        interpretationEl.textContent =
                            `Chance of guessing randomly is ${pct}% (<= 5% significance threshold) — statistically significant difference detected.`;
                        pValueEl.classList.remove('abx-fail');
                        pValueEl.classList.add('abx-success');
                    } else {
                        interpretationEl.textContent =
                            `Chance of guessing randomly is ${pct}% (> 5% significance threshold) — no statistically significant difference proven.`;
                        pValueEl.classList.remove('abx-success');
                        pValueEl.classList.add('abx-fail');
                    }
                }

                if (navPolicy.canAutoSwitchIdle) {
                    Router.switchView('abxResultsView');
                }
            } else if (navPolicy.canAutoSwitchIdle) {
                Router.switchView('abxControlView');
            }
        },
    };

    /* ====================================================================== *
     * 6. WebSocket Client (Backoff, Wake Recovery, & Localhost Mock)         *
     * ====================================================================== */

    const WsClient = {
        socket: null,
        reconnectTimer: null,
        heartbeatTimer: null,
        wakeCheckTimer: null,
        lastRxMs: 0,
        backoffMs: WS_RECONNECT_MIN_MS,

        getGatewayUrl() {
            const proto = window.location.protocol === 'https:' ? 'wss:' : 'ws:';
            const host = window.location.host || window.location.hostname;
            return `${proto}//${host}/ws`;
        },

        init() {
            document.addEventListener('visibilitychange', () => {
                if (document.visibilityState === 'visible') {
                    this.syncHeartbeat();
                    this.handleWakeOrOnline();
                } else {
                    this.syncHeartbeat();
                }
            });
            window.addEventListener('online', () => {
                this.handleWakeOrOnline();
            });

            this.connect();
        },

        clearWakeCheck() {
            if (this.wakeCheckTimer !== null) {
                clearTimeout(this.wakeCheckTimer);
                this.wakeCheckTimer = null;
            }
        },

        forceReconnect() {
            this.clearWakeCheck();
            const stale = this.socket;
            this.socket = null;
            if (stale) {
                try {
                    stale.close();
                } catch (_) {
                    /* ignore */
                }
            }
            this.handleDisconnectedState();
        },

        syncHeartbeat() {
            const shouldBeat =
                Boolean(this.socket && this.socket.readyState === WebSocket.OPEN) &&
                document.visibilityState !== 'hidden';
            if (shouldBeat && this.heartbeatTimer === null) {
                this.heartbeatTimer = setInterval(() => {
                    if (document.visibilityState === 'hidden') {
                        return;
                    }
                    if (
                        this.lastRxMs > 0 &&
                        Date.now() - this.lastRxMs > WS_LIVENESS_TIMEOUT_MS
                    ) {
                        this.forceReconnect();
                        return;
                    }
                    this.sendCommand('ping', 0);
                }, WS_HEARTBEAT_INTERVAL_MS);
            } else if (!shouldBeat && this.heartbeatTimer !== null) {
                clearInterval(this.heartbeatTimer);
                this.heartbeatTimer = null;
            }
        },

        handleWakeOrOnline() {
            if (this.socket && this.socket.readyState === WebSocket.OPEN) {
                const ws = this.socket;
                const probeAtMs = Date.now();
                this.clearWakeCheck();
                this.sendCommand('get_state', 0);
                this.wakeCheckTimer = setTimeout(() => {
                    this.wakeCheckTimer = null;
                    if (this.socket === ws && this.lastRxMs < probeAtMs) {
                        this.forceReconnect();
                    }
                }, WS_WAKE_CHECK_MS);
                return;
            }
            this.backoffMs = WS_RECONNECT_MIN_MS;
            this.connect();
        },

        connect() {
            if (this.reconnectTimer !== null) {
                clearTimeout(this.reconnectTimer);
                this.reconnectTimer = null;
            }

            if (this.socket) {
                if (
                    this.socket.readyState === WebSocket.OPEN ||
                    this.socket.readyState === WebSocket.CONNECTING
                ) {
                    return;
                }
                /* Detach CLOSING/CLOSED socket reference before opening a replacement */
                this.socket = null;
            }

            if (
                window.location.hostname === '127.0.0.1' ||
                window.location.hostname === 'localhost'
            ) {
                MockServer.attach(this);
                return;
            }

            try {
                const ws = new WebSocket(this.getGatewayUrl());
                this.socket = ws;
                ws.addEventListener('open', () => {
                    if (this.socket !== ws) return;
                    this.onOpen();
                });
                ws.addEventListener('close', () => {
                    if (this.socket !== ws) return;
                    this.onClose();
                });
                ws.addEventListener('error', () => {
                    if (this.socket !== ws) return;
                    try {
                        ws.close();
                    } catch (_) {
                        /* ignore */
                    }
                });
                ws.addEventListener('message', (event) => {
                    if (this.socket !== ws) return;
                    this.onMessage(event);
                });
            } catch (_) {
                this.scheduleReconnect();
            }
        },

        onOpen() {
            this.lastRxMs = Date.now();
            AppState.wsConnected = true;
            this.syncHeartbeat();
            PowerControls.renderStatusBadge();
            Router.syncControlStates();
            OtaController.onReconnect();
            this.sendCommand('get_state', 0);
        },

        onClose() {
            this.socket = null;
            this.handleDisconnectedState();
        },

        handleDisconnectedState() {
            this.clearWakeCheck();
            this.syncHeartbeat();
            AppState.wsConnected = false;
            AppState.usbConnected = false;
            AppState.hasSyncedVolume = false;
            AppState.volume.lastServerDb = null;
            AppState.firCapable = true;
            AppState.isIdentityMasked = false;
            AppState.ampChannels = 0;
            AppState.supportedSourcesMask = SOURCE_MASK_ALL;
            AppState.presetOffsetsDb = [0, 0, 0];
            AppState.presetFirLoaded = [false, false, false];
            AppState.presetFirOn = [false, false, false];
            AppState.serverTestMode = BLIND_MODE.NONE;
            AppState.prevBlindTest = {
                mode: BLIND_MODE.NONE,
                isRunning: false,
                isFinished: false,
            };
            AppState.isTestSwitching = false;
            AppState.isSegmentLiked = false;
            AppState.isUnmutedAbRunning = false;

            BlindTestController.stopTimer();
            if (
                AppState.activeView === 'abActiveView' ||
                AppState.activeView === 'abxActiveView'
            ) {
                Router.switchView('mainControlView');
            }

            PowerControls.stopCountdownTimer();
            AppState.power.vbusFault = false;
            AppState.power.crashLockout = false;
            PowerControls.renderStatusBadge();
            PowerControls.renderVbusFault();
            PowerControls.renderCrashLockout();
            document.getElementById('deviceName').textContent = '--';
            document.getElementById('productCode').textContent = '--';
            document.getElementById('fwVersion').textContent = '--';
            document.getElementById('filterName').textContent = '--';
            document.getElementById('deviceTemps').textContent = '--';
            const healthEl = document.getElementById('dspHealth');
            healthEl.textContent = '--';
            healthEl.classList.remove('health-ok', 'health-warn', 'health-fault');
            document.getElementById('volumeValue').textContent = '--.- dB';
            document.getElementById('volumeValue').classList.remove('volume-positive');
            Router.syncControlStates();

            this.scheduleReconnect();
        },

        scheduleReconnect() {
            if (this.reconnectTimer !== null) {
                return;
            }
            const jitter = Math.floor(Math.random() * 400);
            const baseDelay = OtaController.awaitingReboot
                ? WS_RECONNECT_MIN_MS
                : this.backoffMs;
            const delay = baseDelay + jitter;
            if (!OtaController.awaitingReboot) {
                this.backoffMs = Math.min(WS_RECONNECT_MAX_MS, this.backoffMs * 2);
            }
            this.reconnectTimer = setTimeout(() => {
                this.reconnectTimer = null;
                this.connect();
            }, delay);
        },

        onMessage(event) {
            let payload;
            try {
                payload = JSON.parse(event.data);
            } catch (_) {
                return;
            }
            if (!payload || typeof payload !== 'object') {
                return;
            }
            this.lastRxMs = Date.now();
            this.backoffMs = WS_RECONNECT_MIN_MS;
            if (payload.pong) {
                return;
            }

            if (payload.power_status) {
                PowerControls.render(payload.power_status);
            }
            if (payload.amp_state) {
                AmpControls.render(payload.amp_state);
            }
            if (payload.ab_test) {
                BlindTestController.renderStatus(payload.ab_test);
            } else {
                BlindTestController.handleMissingServerTest();
            }

            Router.syncControlStates();
        },

        sendCommand(action, value) {
            if (!this.socket || this.socket.readyState !== WebSocket.OPEN) {
                return false;
            }
            try {
                this.socket.send(JSON.stringify({ action, value }));
                return true;
            } catch (_) {
                return false;
            }
        },
    };

    /* ====================================================================== *
     * 7. Localhost (127.0.0.1 / localhost) Development Mock                  *
     * ====================================================================== */

    const MockServer = {
        amp: {
            usb_connected: true,
            has_valid_state: true,
            fir_capable: true,
            amp_channels: 3,
            supported_sources: 0xF7,
            device_name: 'DSP3-213 (FusionAmp)',
            product_code: 'FA253',
            fw_version: '5.83',
            filter_name: 'FA253 Studio 2-Way',
            is_muted: false,
            preset: 1,
            eq_on: [false, true, true],
            fir_on: [true, true, false],
            fir_loaded: [true, true, false],
            fir_mode: [0, 1, 0],
            fir_loaded_mask: [1, 7, 0],
            fir_enabled_mask: [1, 5, 0],
            preset_source: [4, 1, 0],
            preset_offset_db: [0, 0, -3.0],
            current_source: 4,
            sample_rate_khz: 44.1,
            amp_temp_c: 52,
            psu_temp_c: 54,
            fault_active: false,
            fault_flags: 0,
            clip_active: false,
            thermal_dim: false,
            volume_db: -32.5,
        },
        power: {
            mode: POWER_MODE.AUTO,
            state: POWER_STATE.ON,
            relay_on: true,
            vbus_fault: false,
            crash_lockout: false,
            eco_sleep: false,
            eco_sleeping: false,
            active_trigger_preset: 1,
            off_delay_remaining_ms: 0,
            cooldown_remaining_ms: 0,
        },
        bt: {
            mode: BLIND_MODE.NONE,
            is_running: false,
            is_finished: false,
            is_switching: false,
            elapsed_ms: 0,
            preset_a: 1,
            preset_b: 2,
            likes_total: 0,
            likes_a: 0,
            likes_b: 0,
            exposure_a_ms: 12000,
            exposure_b_ms: 12000,
            active_slot: ABX_SLOT.A,
            current_trial: 1,
            completed_trials: 0,
            total_trials: 16,
            correct_guesses: 0,
            p_value: 1.0,
        },

        attach(client) {
            client.socket = {
                readyState: WebSocket.OPEN,
                send: (raw) => this.handleSend(client, raw),
                close() {},
            };
            client.onOpen();
        },

        emit(client) {
            const masked = this.bt.is_running;
            const ampOut = {
                usb_connected: this.amp.usb_connected,
                has_valid_state: this.amp.has_valid_state,
                fir_capable: this.amp.fir_capable,
                amp_channels: this.amp.amp_channels,
                supported_sources: this.amp.supported_sources,
                device_name: this.amp.device_name,
                product_code: this.amp.product_code,
                fw_version: this.amp.fw_version,
                volume_db: this.amp.volume_db,
                is_muted: this.amp.is_muted,
                fault_active: this.amp.fault_active,
                fault_flags: this.amp.fault_flags,
            };
            if (!masked) {
                ampOut.current_source = this.amp.current_source;
                ampOut.preset = this.amp.preset;
                ampOut.sample_rate_khz = this.amp.sample_rate_khz;
                ampOut.amp_temp_c = this.amp.amp_temp_c;
                ampOut.psu_temp_c = this.amp.psu_temp_c;
                ampOut.clip_active = this.amp.clip_active;
                ampOut.thermal_dim = this.amp.thermal_dim;
                ampOut.eq_on = this.amp.eq_on.slice();
                ampOut.fir_on = this.amp.fir_on.slice();
                ampOut.fir_loaded = this.amp.fir_loaded.slice();
                ampOut.fir_mode = this.amp.fir_mode.slice();
                ampOut.fir_loaded_mask = this.amp.fir_loaded_mask.slice();
                ampOut.fir_enabled_mask = this.amp.fir_enabled_mask.slice();
                ampOut.preset_source = this.amp.preset_source.slice();
                ampOut.preset_offset_db = this.amp.preset_offset_db.slice();
                ampOut.filter_name = this.amp.filter_name;
            }
            const frame = {
                amp_state: ampOut,
                power_status: Object.assign({}, this.power),
            };
            if (this.bt.mode !== BLIND_MODE.NONE) {
                frame.ab_test = Object.assign({}, this.bt);
            }
            client.onMessage({ data: JSON.stringify(frame) });
        },

        handleSend(client, raw) {
            const { action, value } = JSON.parse(raw);
            switch (action) {
                case 'get_state':
                    break;
                case 'ping':
                    client.onMessage({ data: JSON.stringify({ pong: true }) });
                    return;
                case 'set_power_mode':
                    this.power.mode = value;
                    this.power.relay_on = value !== POWER_MODE.FORCE_OFF;
                    this.power.state = this.power.relay_on ? POWER_STATE.ON : POWER_STATE.OFF;
                    this.amp.usb_connected = this.power.relay_on;
                    break;
                case 'clear_crash_lockout':
                    this.power.crash_lockout = false;
                    break;
                case 'set_eco_sleep':
                    this.power.eco_sleep = Boolean(value);
                    break;
                case 'set_preset':
                    this.amp.preset = value;
                    break;
                case 'set_volume':
                    this.amp.volume_db = clampVolume(value, true);
                    this.amp.is_muted = false;
                    break;
                case 'set_mute':
                    this.amp.is_muted = Boolean(value);
                    break;
                case 'set_eq_p1':
                case 'set_eq_p2':
                case 'set_eq_p3': {
                    const idx = parseInt(action.slice(-1), 10) - 1;
                    this.amp.eq_on[idx] = Boolean(value);
                    break;
                }
                case 'set_fir_p1':
                case 'set_fir_p2':
                case 'set_fir_p3': {
                    const idx = parseInt(action.slice(-1), 10) - 1;
                    if (this.amp.fir_loaded[idx]) {
                        const en = Boolean(value);
                        this.amp.fir_on[idx] = en;
                        this.amp.fir_enabled_mask[idx] = en ? this.amp.fir_loaded_mask[idx] : 0;
                    }
                    break;
                }
                case 'set_source_p1':
                case 'set_source_p2':
                case 'set_source_p3': {
                    const idx = parseInt(action.slice(-1), 10) - 1;
                    this.amp.preset_source[idx] = Number(value);
                    break;
                }
                case 'start_test':
                    Object.assign(this.bt, {
                        mode: BLIND_MODE.AB,
                        is_running: true,
                        is_finished: false,
                        is_switching: false,
                        elapsed_ms: 0,
                        preset_a: value.preset_a,
                        preset_b: value.preset_b,
                        likes_total: 0,
                        likes_a: 0,
                        likes_b: 0,
                    });
                    break;
                case 'ab_like':
                    this.bt.likes_total++;
                    this.bt.likes_a++;
                    break;
                case 'start_abx':
                    Object.assign(this.bt, {
                        mode: BLIND_MODE.ABX,
                        is_running: true,
                        is_finished: false,
                        is_switching: false,
                        preset_a: value.preset_a,
                        preset_b: value.preset_b,
                        active_slot: ABX_SLOT.A,
                        current_trial: 1,
                        completed_trials: 0,
                        total_trials: value.trials,
                        correct_guesses: 0,
                        p_value: 1.0,
                    });
                    break;
                case 'abx_select_slot':
                    this.bt.active_slot = value;
                    break;
                case 'abx_guess':
                    this.bt.completed_trials++;
                    if (value) {
                        this.bt.correct_guesses++;
                    }
                    if (this.bt.completed_trials >= this.bt.total_trials) {
                        this.bt.is_running = false;
                        this.bt.is_finished = true;
                        this.bt.p_value = 0.0106;
                    } else {
                        this.bt.current_trial = this.bt.completed_trials + 1;
                        this.bt.active_slot = ABX_SLOT.A;
                    }
                    break;
                case 'stop_test':
                    this.bt.is_running = false;
                    this.bt.is_finished = true;
                    this.bt.p_value = this.bt.completed_trials > 0 ? 0.0352 : NaN;
                    break;
                case 'reset_test':
                    this.bt.is_running = false;
                    this.bt.is_finished = false;
                    break;
                case 'disable_test_mode':
                    this.bt.mode = BLIND_MODE.NONE;
                    this.bt.is_running = false;
                    this.bt.is_finished = false;
                    break;
                default:
                    return;
            }
            this.emit(client);
        },
    };

    /* ====================================================================== *
     * 7b. LAN HTTP OTA Firmware Update Controller                            *
     * ====================================================================== */

    const OtaController = {
        isUploading: false,
        awaitingReboot: false,
        maxSize: 1740800,
        selectedFile: null,
        targetPartition: null,
        rebootSentAtMs: 0,
        rebootCloseTimer: null,
        rebootVerifyInFlight: false,

        init() {
            const openBtn = document.getElementById('openOtaViewBtn');
            const backBtn = document.getElementById('otaBackBtn');
            const fileInput = document.getElementById('otaFileInput');
            const uploadBtn = document.getElementById('otaUploadBtn');

            if (openBtn) {
                openBtn.addEventListener('click', () => this.open());
            }
            if (backBtn) {
                backBtn.addEventListener('click', () => {
                    if (!this.isUploading && !this.awaitingReboot) {
                        Router.switchView('mainControlView');
                    }
                });
            }
            if (fileInput) {
                fileInput.addEventListener('change', (event) => {
                    const files = event.currentTarget.files;
                    this.selectedFile = files && files.length > 0 ? files[0] : null;
                    this.clearMessages();
                    this.renderFileMeta();
                    this.syncUi();
                });
            }
            if (uploadBtn) {
                uploadBtn.addEventListener('click', () => this.startUpload());
            }
        },

        clearRebootTimer() {
            if (this.rebootCloseTimer !== null) {
                clearTimeout(this.rebootCloseTimer);
                this.rebootCloseTimer = null;
            }
        },

        scheduleRebootRecheck(delayMs) {
            this.clearRebootTimer();
            this.rebootCloseTimer = setTimeout(() => {
                this.rebootCloseTimer = null;
                if (!this.awaitingReboot) {
                    return;
                }
                WsClient.backoffMs = WS_RECONNECT_MIN_MS;
                if (WsClient.socket && WsClient.socket.readyState === WebSocket.OPEN) {
                    WsClient.forceReconnect();
                } else {
                    WsClient.connect();
                }
            }, delayMs);
        },

        finishRebootSuccess(info) {
            this.clearRebootTimer();
            this.awaitingReboot = false;
            this.rebootVerifyInFlight = false;
            this.targetPartition = null;
            this.selectedFile = null;
            const fileInput = document.getElementById('otaFileInput');
            if (fileInput) {
                fileInput.value = '';
            }
            if (info) {
                this.applyInfo(info);
            } else {
                this.renderFileMeta();
                this.refreshInfo();
                this.syncUi();
            }
            this.setProgress(100, 'Reconnect complete.');
            this.showSuccess('Firmware update complete — controller is back online!');
        },

        open() {
            this.clearMessages();
            const wrap = document.getElementById('otaProgressWrap');
            if (wrap && !this.isUploading && !this.awaitingReboot) {
                wrap.hidden = true;
            }
            Router.switchView('otaView');
            this.refreshInfo();
            this.syncUi();
        },

        clearMessages() {
            const errEl = document.getElementById('otaErrorMsg');
            const okEl = document.getElementById('otaSuccessMsg');
            if (errEl) {
                errEl.hidden = true;
                errEl.textContent = '';
            }
            if (okEl) {
                okEl.hidden = true;
                okEl.textContent = '';
            }
        },

        showError(msg) {
            const errEl = document.getElementById('otaErrorMsg');
            const okEl = document.getElementById('otaSuccessMsg');
            if (okEl) {
                okEl.hidden = true;
            }
            if (errEl) {
                errEl.textContent = msg;
                errEl.hidden = false;
            }
        },

        showSuccess(msg) {
            const errEl = document.getElementById('otaErrorMsg');
            const okEl = document.getElementById('otaSuccessMsg');
            if (errEl) {
                errEl.hidden = true;
            }
            if (okEl) {
                okEl.textContent = msg;
                okEl.hidden = false;
            }
        },

        formatKb(bytes) {
            return `${(bytes / 1024).toFixed(1)} KB`;
        },

        renderFileMeta() {
            const metaEl = document.getElementById('otaFileMeta');
            if (!metaEl) {
                return;
            }
            if (!this.selectedFile) {
                metaEl.textContent = 'Select usb_amp_control.bin from your build folder.';
                return;
            }
            const maxKb = this.maxSize > 0 ? ` / max ${this.formatKb(this.maxSize)}` : '';
            metaEl.textContent = `${this.selectedFile.name} (${this.formatKb(this.selectedFile.size)}${maxKb})`;
        },

        refreshInfo() {
            const isLocalMock =
                window.location.hostname === '127.0.0.1' ||
                window.location.hostname === 'localhost';
            if (isLocalMock) {
                this.applyInfo({
                    version: 'dev-mock',
                    build_date: 'local',
                    build_time: '',
                    running_partition: 'ota_0',
                    next_partition: 'ota_1',
                    max_size: 1740800,
                });
                return;
            }
            fetch('/api/ota/info', { cache: 'no-store' })
                .then((res) => (res.ok ? res.json() : Promise.reject(new Error(`HTTP ${res.status}`))))
                .then((data) => {
                    if (data && data.ok) {
                        this.applyInfo(data);
                    }
                })
                .catch(() => {
                    /* Leave existing placeholders if offline */
                });
        },

        applyInfo(info) {
            const verEl = document.getElementById('otaCurrentVersion');
            const buildEl = document.getElementById('otaBuildDate');
            const runEl = document.getElementById('otaRunningPart');
            const nextEl = document.getElementById('otaNextPart');
            if (Number(info.max_size) > 0) {
                this.maxSize = Number(info.max_size);
            }
            if (verEl) {
                verEl.textContent = info.version || '--';
            }
            if (buildEl) {
                buildEl.textContent =
                    info.build_date
                        ? `${info.build_date}${info.build_time ? ` ${info.build_time}` : ''}`
                        : '--';
            }
            if (runEl) {
                runEl.textContent = info.running_partition || '--';
            }
            if (nextEl) {
                nextEl.textContent = info.next_partition
                    ? `${info.next_partition} (${Math.round(this.maxSize / 1024)} KB)`
                    : '--';
            }
            this.renderFileMeta();
            this.syncUi();
        },

        syncUi() {
            const relayWarn = document.getElementById('otaRelayWarning');
            const uploadBtn = document.getElementById('otaUploadBtn');
            const fileInput = document.getElementById('otaFileInput');
            const backBtn = document.getElementById('otaBackBtn');
            const busy = this.isUploading || this.awaitingReboot;

            if (relayWarn) {
                relayWarn.hidden = !AppState.power.relayOn;
            }
            if (fileInput) {
                fileInput.disabled = busy;
            }
            if (backBtn) {
                backBtn.disabled = busy;
            }
            if (uploadBtn) {
                const fileOk =
                    this.selectedFile !== null &&
                    this.selectedFile.size > 0 &&
                    (this.maxSize === 0 || this.selectedFile.size <= this.maxSize);
                uploadBtn.disabled =
                    busy || !AppState.wsConnected || AppState.power.relayOn || !fileOk;
            }
        },

        setProgress(pct, text) {
            const wrap = document.getElementById('otaProgressWrap');
            const bar = document.getElementById('otaProgressBar');
            const statusEl = document.getElementById('otaStatusText');
            if (wrap) {
                wrap.hidden = false;
            }
            if (bar) {
                bar.style.width = `${Math.max(0, Math.min(100, pct))}%`;
            }
            if (statusEl) {
                statusEl.textContent = text;
            }
        },

        startUpload() {
            if (this.isUploading || this.awaitingReboot || !this.selectedFile) {
                return;
            }
            if (AppState.power.relayOn) {
                this.showError('Turn amplifier OFF before uploading firmware.');
                return;
            }
            if (this.maxSize > 0 && this.selectedFile.size > this.maxSize) {
                this.showError(
                    `File exceeds OTA slot limit (${this.formatKb(this.maxSize)}).`
                );
                return;
            }

            this.clearMessages();
            this.isUploading = true;
            this.syncUi();
            this.setProgress(0, 'Starting upload…');

            const file = this.selectedFile;
            const xhr = new XMLHttpRequest();
            xhr.open('POST', '/api/ota/upload', true);
            xhr.setRequestHeader('Content-Type', 'application/octet-stream');
            xhr.timeout = 125000;

            xhr.upload.onprogress = (ev) => {
                if (ev.lengthComputable && ev.total > 0) {
                    const pct = Math.round((ev.loaded / ev.total) * 100);
                    const text =
                        pct >= 100
                            ? 'Verifying image checksum…'
                            : `Uploading… ${pct}% (${this.formatKb(ev.loaded)} / ${this.formatKb(ev.total)})`;
                    this.setProgress(pct, text);
                }
            };

            xhr.onload = () => {
                this.isUploading = false;
                let data = null;
                try {
                    data = JSON.parse(xhr.responseText);
                } catch (_) {
                    data = null;
                }

                if (xhr.status >= 200 && xhr.status < 300 && data && data.ok) {
                    this.awaitingReboot = true;
                    this.rebootVerifyInFlight = false;
                    this.targetPartition = data.partition ? String(data.partition) : null;
                    this.rebootSentAtMs = Date.now();
                    WsClient.backoffMs = WS_RECONNECT_MIN_MS;
                    this.setProgress(100, 'Rebooting into updated firmware…');
                    this.showSuccess(
                        `Flashed ${data.version || 'firmware'} to ${data.partition || 'next slot'}. Waiting for controller to reconnect…`
                    );
                    this.syncUi();
                    /* Firmware closes WS sessions right before reboot (~800 ms);
                     * if the FIN is lost or WS reconnected prematurely inside the
                     * pre-reboot window, force a clean reconnect to verify boot. */
                    this.scheduleRebootRecheck(1100);
                } else {
                    const errMsg =
                        (data && data.error) ||
                        `Firmware upload failed (HTTP ${xhr.status}).`;
                    this.showError(errMsg);
                    this.syncUi();
                }
            };

            xhr.onerror = () => {
                this.isUploading = false;
                this.showError('Network error during firmware upload.');
                this.syncUi();
            };

            xhr.ontimeout = () => {
                this.isUploading = false;
                this.showError('Firmware upload timed out.');
                this.syncUi();
            };

            xhr.send(file);
        },

        onReconnect() {
            if (!this.awaitingReboot || this.rebootVerifyInFlight) {
                return;
            }
            this.clearRebootTimer();

            const isLocalMock =
                window.location.hostname === '127.0.0.1' ||
                window.location.hostname === 'localhost';
            if (isLocalMock) {
                this.finishRebootSuccess(null);
                return;
            }

            this.rebootVerifyInFlight = true;
            const ctrl =
                typeof AbortController === 'function' ? new AbortController() : null;
            const fetchTimer = setTimeout(() => {
                if (ctrl) {
                    ctrl.abort();
                }
            }, 4000);
            const fetchOpts = ctrl
                ? { cache: 'no-store', signal: ctrl.signal }
                : { cache: 'no-store' };

            fetch('/api/ota/info', fetchOpts)
                .then((res) => (res.ok ? res.json() : Promise.reject(new Error(`HTTP ${res.status}`))))
                .then((info) => {
                    clearTimeout(fetchTimer);
                    this.rebootVerifyInFlight = false;
                    if (!this.awaitingReboot) {
                        return;
                    }
                    if (!info || !info.ok) {
                        this.scheduleRebootRecheck(1200);
                        return;
                    }

                    const elapsedMs = Date.now() - this.rebootSentAtMs;
                    const runningPart = info.running_partition
                        ? String(info.running_partition)
                        : '';
                    const inProgress = Boolean(info.ota_in_progress);
                    const expectedPart = this.targetPartition;
                    const matchedTarget =
                        expectedPart !== null
                            ? runningPart === expectedPart
                            : elapsedMs >= 1500;

                    if (!inProgress && matchedTarget) {
                        this.finishRebootSuccess(info);
                        return;
                    }

                    /* Still talking to the pre-reboot firmware instance (e.g. WS
                     * reconnected inside the 800 ms pre-reboot window) or reboot
                     * has not completed yet. */
                    if (inProgress || elapsedMs < 4000) {
                        this.scheduleRebootRecheck(1200);
                        return;
                    }

                    /* Controller booted after the reboot window on the previous
                     * slot (bootloader rollback). */
                    this.awaitingReboot = false;
                    this.targetPartition = null;
                    this.applyInfo(info);
                    this.setProgress(100, 'Rollback detected.');
                    this.showError(
                        `Controller restarted on ${runningPart || 'previous partition'} instead of ${expectedPart || 'the new slot'} (rollback occurred).`
                    );
                    this.syncUi();
                })
                .catch(() => {
                    clearTimeout(fetchTimer);
                    this.rebootVerifyInFlight = false;
                    if (this.awaitingReboot) {
                        this.scheduleRebootRecheck(1200);
                    }
                });
        },
    };

    /* ====================================================================== *
     * 7c. Diagnostics & Hostname Controller                                  *
     * ====================================================================== */

    const DiagController = {
        fetchCtrl: null,
        saveCtrl: null,
        redirectTimer: null,
        copyResetTimer: null,
        lastBacktraceText: '',
        reportedHostname: '',

        init() {
            const openBtn = document.getElementById('openDiagViewBtn');
            const backBtn = document.getElementById('diagBackBtn');
            const refreshBtn = document.getElementById('diagRefreshBtn');
            const saveBtn = document.getElementById('diagHostnameSaveBtn');
            const hostInput = document.getElementById('diagHostnameInput');
            const copyBtBtn = document.getElementById('diagCopyBtBtn');

            if (openBtn) {
                openBtn.addEventListener('click', () => this.open());
            }
            if (backBtn) {
                backBtn.addEventListener('click', () => {
                    Router.switchView('mainControlView');
                });
            }
            if (refreshBtn) {
                refreshBtn.addEventListener('click', () => this.refresh());
            }
            if (saveBtn) {
                saveBtn.addEventListener('click', () => this.saveHostname());
            }
            if (hostInput) {
                hostInput.addEventListener('keydown', (event) => {
                    if (event.key === 'Enter') {
                        event.preventDefault();
                        this.saveHostname();
                    }
                });
            }
            if (copyBtBtn) {
                copyBtBtn.addEventListener('click', () => this.copyBacktrace());
            }
        },

        onLeave() {
            if (this.fetchCtrl) {
                this.fetchCtrl.abort();
                this.fetchCtrl = null;
            }
            if (this.saveCtrl) {
                this.saveCtrl.abort();
                this.saveCtrl = null;
            }
            if (this.redirectTimer !== null) {
                clearTimeout(this.redirectTimer);
                this.redirectTimer = null;
            }
        },

        open() {
            this.clearMessages();
            Router.switchView('diagView');
            this.refresh();
        },

        clearMessages() {
            const errEl = document.getElementById('diagErrorMsg');
            const hostErr = document.getElementById('diagHostnameError');
            const hostOk = document.getElementById('diagHostnameSuccess');
            if (errEl) {
                errEl.hidden = true;
                errEl.textContent = '';
            }
            if (hostErr) {
                hostErr.hidden = true;
                hostErr.textContent = '';
            }
            if (hostOk) {
                hostOk.hidden = true;
            }
        },

        showError(msg) {
            const errEl = document.getElementById('diagErrorMsg');
            if (errEl) {
                errEl.textContent = msg;
                errEl.hidden = false;
            }
        },

        setText(id, val) {
            const el = document.getElementById(id);
            if (el) {
                el.textContent = val;
            }
        },

        formatUptime(sec) {
            if (!Number.isFinite(sec) || sec < 0) {
                return '--';
            }
            const s = Math.floor(sec);
            const days = Math.floor(s / 86400);
            const hrs = Math.floor((s % 86400) / 3600);
            const mins = Math.floor((s % 3600) / 60);
            const remS = s % 60;
            const pad = (n) => String(n).padStart(2, '0');
            if (days > 0) {
                return `${days}d ${pad(hrs)}:${pad(mins)}:${pad(remS)}`;
            }
            return `${pad(hrs)}:${pad(mins)}:${pad(remS)}`;
        },

        formatBytes(bytes) {
            if (!Number.isFinite(bytes) || bytes < 0) {
                return '--';
            }
            const kib = bytes / 1024;
            return `${Math.round(bytes)} B (${kib.toFixed(1)} KiB)`;
        },

        renderKeyValueList(containerId, obj, unitSuffix) {
            const dl = document.getElementById(containerId);
            if (!dl) {
                return;
            }
            while (dl.firstChild) {
                dl.removeChild(dl.firstChild);
            }
            if (!obj || typeof obj !== 'object') {
                return;
            }
            const entries = Object.entries(obj);
            entries.forEach(([key, val]) => {
                const row = document.createElement('div');
                row.className = 'device-info-row';
                const dt = document.createElement('dt');
                dt.textContent = String(key);
                const dd = document.createElement('dd');
                dd.textContent =
                    val !== null && val !== undefined
                        ? `${String(val)}${unitSuffix || ''}`
                        : '--';
                row.appendChild(dt);
                row.appendChild(dd);
                dl.appendChild(row);
            });
        },

        renderDiag(data) {
            if (!data || typeof data !== 'object') {
                this.showError('Diagnostics unavailable (invalid response).');
                return;
            }

            /* Hostname */
            const net = data.net && typeof data.net === 'object' ? data.net : {};
            const hostInput = document.getElementById('diagHostnameInput');
            if (typeof net.hostname === 'string' && net.hostname.length > 0) {
                this.reportedHostname = net.hostname;
                if (hostInput && document.activeElement !== hostInput) {
                    hostInput.value = net.hostname;
                }
            }

            /* 1. Resets */
            const reset = data.reset && typeof data.reset === 'object' ? data.reset : {};
            this.setText('diagUptime', this.formatUptime(Number(data.uptime_s)));
            this.setText(
                'diagBoots',
                Number.isFinite(Number(reset.boots)) ? String(reset.boots) : '--'
            );
            this.setText(
                'diagResetReason',
                typeof reset.reason === 'string' ? reset.reason : '--'
            );
            if (reset.counts && typeof reset.counts === 'object') {
                const parts = Object.entries(reset.counts).map(
                    ([k, v]) => `${k}: ${v}`
                );
                this.setText('diagResetCounts', parts.length > 0 ? parts.join(', ') : '--');
            } else {
                this.setText('diagResetCounts', '--');
            }

            /* 2. Power */
            const power = data.power && typeof data.power === 'object' ? data.power : {};
            this.setText(
                'diagRelayCycles',
                Number.isFinite(Number(power.relay_cycles))
                    ? String(power.relay_cycles)
                    : '--'
            );
            this.setText(
                'diagCrashStreak',
                Number.isFinite(Number(power.crash_streak))
                    ? String(power.crash_streak)
                    : '--'
            );
            this.setText(
                'diagCrashLockout',
                typeof power.crash_lockout === 'boolean'
                    ? power.crash_lockout
                        ? 'Yes'
                        : 'No'
                    : '--'
            );

            /* 3. Memory */
            const heap = data.heap && typeof data.heap === 'object' ? data.heap : {};
            this.setText('diagHeapFree', this.formatBytes(Number(heap.free)));
            this.setText('diagHeapMin', this.formatBytes(Number(heap.min_free)));
            this.setText(
                'diagHeapLargest',
                this.formatBytes(Number(heap.largest_block))
            );
            this.renderKeyValueList('diagStackList', data.stack_min_free, ' B');

            /* 4. Wi-Fi */
            const wifi = data.wifi && typeof data.wifi === 'object' ? data.wifi : {};
            this.setText(
                'diagWifiConnected',
                typeof wifi.connected === 'boolean'
                    ? wifi.connected
                        ? 'Yes'
                        : 'No'
                    : '--'
            );
            this.setText(
                'diagWifiRssi',
                wifi.rssi !== undefined && Number.isFinite(Number(wifi.rssi))
                    ? `${wifi.rssi} dBm`
                    : '--'
            );
            this.setText(
                'diagWifiChannel',
                wifi.channel !== undefined && Number.isFinite(Number(wifi.channel))
                    ? String(wifi.channel)
                    : '--'
            );
            this.setText(
                'diagWifiDisconnects',
                Number.isFinite(Number(wifi.disconnects))
                    ? String(wifi.disconnects)
                    : '--'
            );
            this.setText(
                'diagWifiLastReason',
                Number.isFinite(Number(wifi.last_disconnect_reason))
                    ? String(wifi.last_disconnect_reason)
                    : '--'
            );
            this.setText(
                'diagWifiConnectErrs',
                Number.isFinite(Number(wifi.connect_errors))
                    ? String(wifi.connect_errors)
                    : '--'
            );
            this.setText(
                'diagWifiRestarts',
                Number.isFinite(Number(wifi.restarts)) ? String(wifi.restarts) : '--'
            );

            /* 5. USB */
            const usb = data.usb && typeof data.usb === 'object' ? data.usb : {};
            this.setText(
                'diagUsbPortCycles',
                Number.isFinite(Number(usb.port_cycles)) ? String(usb.port_cycles) : '--'
            );
            this.setText(
                'diagUsbReopens',
                Number.isFinite(Number(usb.reopens)) ? String(usb.reopens) : '--'
            );
            this.setText(
                'diagUsbEpRecoveries',
                Number.isFinite(Number(usb.ep_recoveries))
                    ? String(usb.ep_recoveries)
                    : '--'
            );

            /* 6. Liveness */
            const liveness =
                data.liveness && typeof data.liveness === 'object' ? data.liveness : {};
            this.setText(
                'diagLivenessRounds',
                Number.isFinite(Number(liveness.rounds)) ? String(liveness.rounds) : '--'
            );
            this.renderKeyValueList('diagLivenessList', liveness.max_answer_ms, ' ms');

            /* 7. Core dump */
            const cd =
                data.coredump && typeof data.coredump === 'object' ? data.coredump : {};
            const cdPresent = Boolean(cd.present);
            this.setText('diagCoredumpPresent', cdPresent ? 'Yes' : 'No');
            const cdDetails = document.getElementById('diagCoredumpDetails');
            if (cdDetails) {
                cdDetails.hidden = !cdPresent;
            }
            if (cdPresent) {
                this.setText(
                    'diagCoredumpTask',
                    typeof cd.task === 'string' && cd.task ? cd.task : '--'
                );
                this.setText(
                    'diagCoredumpPc',
                    typeof cd.pc === 'string' && cd.pc ? cd.pc : '--'
                );
                this.setText(
                    'diagCoredumpSha',
                    typeof cd.app_sha256 === 'string' && cd.app_sha256
                        ? cd.app_sha256
                        : '--'
                );
                const btArr = Array.isArray(cd.backtrace) ? cd.backtrace : [];
                const btText = btArr.map((addr) => String(addr)).join(' ');
                this.lastBacktraceText = btText;
                this.setText('diagCoredumpBt', btText || '(no backtrace frames)');
            } else {
                this.lastBacktraceText = '';
                this.setText('diagCoredumpBt', '');
            }
        },

        refresh() {
            if (this.fetchCtrl) {
                this.fetchCtrl.abort();
            }
            const errEl = document.getElementById('diagErrorMsg');
            if (errEl) {
                errEl.hidden = true;
                errEl.textContent = '';
            }
            const refreshBtn = document.getElementById('diagRefreshBtn');
            if (refreshBtn) {
                refreshBtn.disabled = true;
            }

            const ctrl = new AbortController();
            this.fetchCtrl = ctrl;
            const timer = setTimeout(() => ctrl.abort(), 4000);

            fetch('/api/diag', { cache: 'no-store', signal: ctrl.signal })
                .then((resp) => {
                    if (!resp.ok) {
                        throw new Error(`HTTP ${resp.status}`);
                    }
                    return resp.json();
                })
                .then((data) => {
                    clearTimeout(timer);
                    if (this.fetchCtrl === ctrl) {
                        this.fetchCtrl = null;
                    }
                    this.renderDiag(data);
                })
                .catch((err) => {
                    clearTimeout(timer);
                    if (this.fetchCtrl === ctrl) {
                        this.fetchCtrl = null;
                    }
                    if (AppState.activeView !== 'diagView') {
                        return;
                    }
                    const reason =
                        err && err.name === 'AbortError'
                            ? 'Request timed out.'
                            : 'Diagnostics unavailable (controller offline or mock mode).';
                    this.showError(reason);
                })
                .finally(() => {
                    if (refreshBtn) {
                        refreshBtn.disabled = false;
                    }
                });
        },

        saveHostname() {
            const input = document.getElementById('diagHostnameInput');
            const saveBtn = document.getElementById('diagHostnameSaveBtn');
            const errEl = document.getElementById('diagHostnameError');
            const okEl = document.getElementById('diagHostnameSuccess');
            const okText = document.getElementById('diagHostnameSuccessText');
            const okLink = document.getElementById('diagHostnameLink');
            if (!input) {
                return;
            }

            if (this.redirectTimer !== null) {
                clearTimeout(this.redirectTimer);
                this.redirectTimer = null;
            }
            if (errEl) {
                errEl.hidden = true;
                errEl.textContent = '';
            }
            if (okEl) {
                okEl.hidden = true;
            }

            const hostname = input.value.trim();
            if (this.saveCtrl) {
                this.saveCtrl.abort();
            }
            const ctrl = new AbortController();
            this.saveCtrl = ctrl;
            const timer = setTimeout(() => ctrl.abort(), 4000);
            if (saveBtn) {
                saveBtn.disabled = true;
            }

            fetch('/api/hostname', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ hostname }),
                signal: ctrl.signal,
            })
                .then((resp) =>
                    resp
                        .json()
                        .catch(() => ({}))
                        .then((body) => ({ ok: resp.ok, status: resp.status, body }))
                )
                .then(({ ok, status, body }) => {
                    clearTimeout(timer);
                    if (this.saveCtrl === ctrl) {
                        this.saveCtrl = null;
                    }
                    if (!ok || !body || !body.ok) {
                        const msg =
                            body && typeof body.error === 'string' && body.error
                                ? body.error
                                : `Failed to save hostname (HTTP ${status}).`;
                        if (errEl) {
                            errEl.textContent = msg;
                            errEl.hidden = false;
                        }
                        return;
                    }

                    const newHost =
                        typeof body.hostname === 'string' ? body.hostname : hostname;
                    const newUrl =
                        typeof body.url === 'string' && body.url.startsWith('http://')
                            ? body.url
                            : `http://${newHost}.local/`;
                    const prevHost = this.reportedHostname;
                    this.reportedHostname = newHost;
                    input.value = newHost;

                    const isMdnsPage = window.location.hostname
                        .toLowerCase()
                        .endsWith('.local');
                    const shouldRedirect =
                        isMdnsPage &&
                        prevHost !== '' &&
                        newHost.toLowerCase() !== prevHost.toLowerCase();

                    if (okText) {
                        okText.textContent = shouldRedirect
                            ? 'Hostname saved. Redirecting in 3 s to'
                            : 'Hostname saved. Address:';
                    }
                    if (okLink) {
                        okLink.href = newUrl;
                        okLink.textContent = newUrl;
                    }
                    if (okEl) {
                        okEl.hidden = false;
                    }

                    if (shouldRedirect) {
                        this.redirectTimer = setTimeout(() => {
                            this.redirectTimer = null;
                            window.location.href = newUrl;
                        }, 3000);
                    }
                })
                .catch((err) => {
                    clearTimeout(timer);
                    if (this.saveCtrl === ctrl) {
                        this.saveCtrl = null;
                    }
                    if (errEl) {
                        errEl.textContent =
                            err && err.name === 'AbortError'
                                ? 'Hostname update timed out.'
                                : 'Failed to reach controller.';
                        errEl.hidden = false;
                    }
                })
                .finally(() => {
                    if (saveBtn) {
                        saveBtn.disabled = false;
                    }
                });
        },

        copyBacktrace() {
            const text = this.lastBacktraceText;
            const btn = document.getElementById('diagCopyBtBtn');
            if (!text) {
                return;
            }
            const showCopied = () => {
                if (!btn) {
                    return;
                }
                btn.textContent = 'Copied';
                if (this.copyResetTimer !== null) {
                    clearTimeout(this.copyResetTimer);
                }
                this.copyResetTimer = setTimeout(() => {
                    this.copyResetTimer = null;
                    btn.textContent = 'Copy Backtrace';
                }, 1500);
            };

            if (navigator.clipboard && typeof navigator.clipboard.writeText === 'function') {
                navigator.clipboard
                    .writeText(text)
                    .then(showCopied)
                    .catch(() => this.fallbackCopyText(text, showCopied));
            } else {
                this.fallbackCopyText(text, showCopied);
            }
        },

        fallbackCopyText(text, onDone) {
            try {
                const ta = document.createElement('textarea');
                ta.value = text;
                ta.setAttribute('readonly', '');
                ta.style.position = 'fixed';
                ta.style.opacity = '0';
                document.body.appendChild(ta);
                ta.select();
                document.execCommand('copy');
                document.body.removeChild(ta);
                if (onDone) {
                    onDone();
                }
            } catch (_) {
                /* Ignore clipboard failures on restricted browsers */
            }
        },
    };

    const WebhookController = {
        HOOK_SPECS: [
            { trigger: 1, event: 'on' },
            { trigger: 1, event: 'off' },
            { trigger: 2, event: 'on' },
            { trigger: 2, event: 'off' },
            { trigger: 3, event: 'on' },
            { trigger: 3, event: 'off' },
        ],
        fetchCtrl: null,
        fetchAbortTimer: null,
        pendingActions: new Map(),
        testRefreshTimer: null,

        rowKey(trigger, eventName) {
            return `${trigger}_${eventName}`;
        },

        init() {
            const openBtn = document.getElementById('openWebhookViewBtn');
            const backBtn = document.getElementById('webhookBackBtn');
            const refreshBtn = document.getElementById('webhookRefreshBtn');

            if (openBtn) {
                openBtn.addEventListener('click', () => this.open());
            }
            if (backBtn) {
                backBtn.addEventListener('click', () => {
                    Router.switchView('mainControlView');
                });
            }
            if (refreshBtn) {
                refreshBtn.addEventListener('click', () => this.refresh());
            }

            this.HOOK_SPECS.forEach(({ trigger, event }) => {
                const key = this.rowKey(trigger, event);
                const saveBtn = document.getElementById(`webhookSave_${key}`);
                const testBtn = document.getElementById(`webhookTest_${key}`);
                const urlInput = document.getElementById(`webhookUrl_${key}`);

                if (saveBtn) {
                    saveBtn.addEventListener('click', () => this.saveHook(trigger, event));
                }
                if (testBtn) {
                    testBtn.addEventListener('click', () => this.testHook(trigger, event));
                }
                if (urlInput) {
                    urlInput.addEventListener('keydown', (e) => {
                        if (e.key === 'Enter') {
                            e.preventDefault();
                            this.saveHook(trigger, event);
                        }
                    });
                }
            });
        },

        onLeave() {
            if (this.fetchAbortTimer !== null) {
                clearTimeout(this.fetchAbortTimer);
                this.fetchAbortTimer = null;
            }
            if (this.fetchCtrl) {
                this.fetchCtrl.abort();
                this.fetchCtrl = null;
            }
            this.pendingActions.forEach((entry) => {
                clearTimeout(entry.timer);
                entry.ctrl.abort();
            });
            this.pendingActions.clear();
            if (this.testRefreshTimer !== null) {
                clearTimeout(this.testRefreshTimer);
                this.testRefreshTimer = null;
            }
        },

        open() {
            this.clearMessages();
            Router.switchView('webhookView');
            this.refresh();
        },

        clearMessages() {
            const errEl = document.getElementById('webhookErrorMsg');
            if (errEl) {
                errEl.hidden = true;
                errEl.textContent = '';
            }
            this.HOOK_SPECS.forEach(({ trigger, event }) => {
                const msgEl = document.getElementById(
                    `webhookMsg_${this.rowKey(trigger, event)}`
                );
                if (msgEl) {
                    msgEl.hidden = true;
                    msgEl.textContent = '';
                    msgEl.classList.remove('ok', 'err');
                }
            });
        },

        showError(msg) {
            const errEl = document.getElementById('webhookErrorMsg');
            if (errEl) {
                errEl.textContent = msg;
                errEl.hidden = false;
            }
        },

        showRowMsg(trigger, eventName, msg, isError) {
            const msgEl = document.getElementById(
                `webhookMsg_${this.rowKey(trigger, eventName)}`
            );
            if (!msgEl) {
                return;
            }
            msgEl.textContent = msg;
            msgEl.classList.toggle('ok', !isError);
            msgEl.classList.toggle('err', Boolean(isError));
            msgEl.hidden = false;
        },

        clearRowMsg(trigger, eventName) {
            const msgEl = document.getElementById(
                `webhookMsg_${this.rowKey(trigger, eventName)}`
            );
            if (!msgEl) {
                return;
            }
            msgEl.hidden = true;
            msgEl.textContent = '';
            msgEl.classList.remove('ok', 'err');
        },

        formatAge(ageSec) {
            if (!Number.isFinite(ageSec) || ageSec < 0) {
                return '0s ago';
            }
            const s = Math.floor(ageSec);
            if (s < 60) {
                return `${s}s ago`;
            }
            const mins = Math.floor(s / 60);
            const remS = s % 60;
            if (mins < 60) {
                return `${mins}m ${remS}s ago`;
            }
            const hrs = Math.floor(mins / 60);
            const remM = mins % 60;
            return `${hrs}h ${remM}m ago`;
        },

        formatLastStatus(last) {
            if (!last || typeof last !== 'object') {
                return { text: 'Never sent', cls: '' };
            }
            const ageStr = this.formatAge(Number(last.age_s));
            const status = Number(last.http_status) || 0;
            const attempts = Number(last.attempts) || 0;
            const attemptsStr = attempts === 1 ? '1 attempt' : `${attempts} attempts`;
            const errClass = typeof last.error === 'string' && last.error ? last.error : 'error';

            if (last.ok) {
                return {
                    text: `OK (${ageStr}, HTTP ${status}, ${attemptsStr})`,
                    cls: 'ok',
                };
            }
            const statusPart = status > 0 ? `, HTTP ${status}` : '';
            return {
                text: `Failed: ${errClass} (${ageStr}${statusPart}, ${attemptsStr})`,
                cls: 'err',
            };
        },

        renderWebhooks(data) {
            if (!data || typeof data !== 'object' || !Array.isArray(data.hooks)) {
                this.showError('Webhooks unavailable (invalid response).');
                return;
            }

            const statsEl = document.getElementById('webhookStats');
            if (statsEl && data.stats && typeof data.stats === 'object') {
                const sent = Number(data.stats.sent) || 0;
                const failed = Number(data.stats.failed) || 0;
                const dropped = Number(data.stats.dropped) || 0;
                statsEl.textContent = `Sent: ${sent} · Failed: ${failed} · Dropped: ${dropped}`;
                statsEl.hidden = false;
            }

            const maxLen = Number(data.url_max_len);
            data.hooks.forEach((hook) => {
                if (!hook || typeof hook !== 'object') {
                    return;
                }
                const trigger = Number(hook.trigger);
                const eventName = hook.event === 'on' || hook.event === 'off' ? hook.event : '';
                if (!eventName || trigger < 1 || trigger > 3) {
                    return;
                }
                const key = this.rowKey(trigger, eventName);
                const enabledEl = document.getElementById(`webhookEnabled_${key}`);
                const urlEl = document.getElementById(`webhookUrl_${key}`);
                const statusEl = document.getElementById(`webhookStatus_${key}`);

                if (enabledEl && document.activeElement !== enabledEl) {
                    enabledEl.checked = Boolean(hook.enabled);
                }
                if (urlEl) {
                    if (Number.isFinite(maxLen) && maxLen > 0) {
                        urlEl.maxLength = maxLen;
                    }
                    if (document.activeElement !== urlEl) {
                        urlEl.value = typeof hook.url === 'string' ? hook.url : '';
                    }
                }
                if (statusEl) {
                    const formatted = this.formatLastStatus(hook.last);
                    statusEl.textContent = formatted.text;
                    statusEl.classList.toggle('ok', formatted.cls === 'ok');
                    statusEl.classList.toggle('err', formatted.cls === 'err');
                }
            });
        },

        refresh() {
            if (this.fetchAbortTimer !== null) {
                clearTimeout(this.fetchAbortTimer);
                this.fetchAbortTimer = null;
            }
            if (this.fetchCtrl) {
                this.fetchCtrl.abort();
            }

            const errEl = document.getElementById('webhookErrorMsg');
            if (errEl) {
                errEl.hidden = true;
                errEl.textContent = '';
            }
            const refreshBtn = document.getElementById('webhookRefreshBtn');
            if (refreshBtn) {
                refreshBtn.disabled = true;
            }

            const ctrl = new AbortController();
            this.fetchCtrl = ctrl;
            const timer = setTimeout(() => ctrl.abort(), 4000);
            this.fetchAbortTimer = timer;

            fetch('/api/webhooks', { cache: 'no-store', signal: ctrl.signal })
                .then((resp) => {
                    if (!resp.ok) {
                        throw new Error(`HTTP ${resp.status}`);
                    }
                    return resp.json();
                })
                .then((data) => {
                    clearTimeout(timer);
                    if (this.fetchCtrl === ctrl) {
                        this.fetchCtrl = null;
                        this.fetchAbortTimer = null;
                    }
                    this.renderWebhooks(data);
                })
                .catch((err) => {
                    clearTimeout(timer);
                    if (this.fetchCtrl === ctrl) {
                        this.fetchCtrl = null;
                        this.fetchAbortTimer = null;
                    }
                    if (AppState.activeView !== 'webhookView') {
                        return;
                    }
                    const reason =
                        err && err.name === 'AbortError'
                            ? 'Webhooks unavailable (request timed out).'
                            : 'Webhooks unavailable (controller offline, older firmware, or mock mode).';
                    this.showError(reason);
                })
                .finally(() => {
                    if (refreshBtn) {
                        refreshBtn.disabled = false;
                    }
                });
        },

        saveHook(trigger, eventName) {
            const key = this.rowKey(trigger, eventName);
            const enabledEl = document.getElementById(`webhookEnabled_${key}`);
            const urlEl = document.getElementById(`webhookUrl_${key}`);
            const saveBtn = document.getElementById(`webhookSave_${key}`);
            if (!enabledEl || !urlEl) {
                return;
            }

            this.clearRowMsg(trigger, eventName);
            const actionKey = `save_${key}`;
            const prev = this.pendingActions.get(actionKey);
            if (prev) {
                clearTimeout(prev.timer);
                prev.ctrl.abort();
                this.pendingActions.delete(actionKey);
            }

            const ctrl = new AbortController();
            const timer = setTimeout(() => ctrl.abort(), 4000);
            const entry = { ctrl, timer };
            this.pendingActions.set(actionKey, entry);
            if (saveBtn) {
                saveBtn.disabled = true;
            }

            fetch('/api/webhooks', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({
                    trigger,
                    event: eventName,
                    enabled: Boolean(enabledEl.checked),
                    url: urlEl.value.trim(),
                }),
                signal: ctrl.signal,
            })
                .then((resp) =>
                    resp
                        .json()
                        .catch(() => ({}))
                        .then((body) => ({ ok: resp.ok, status: resp.status, body }))
                )
                .then(({ ok, status, body }) => {
                    clearTimeout(timer);
                    if (this.pendingActions.get(actionKey) === entry) {
                        this.pendingActions.delete(actionKey);
                    }
                    if (!ok || !body || !body.ok) {
                        const msg =
                            body && typeof body.error === 'string' && body.error
                                ? body.error
                                : `Failed to save webhook (HTTP ${status}).`;
                        this.showRowMsg(trigger, eventName, msg, true);
                        return;
                    }
                    urlEl.value = urlEl.value.trim();
                    this.showRowMsg(trigger, eventName, 'Saved.', false);
                })
                .catch((err) => {
                    clearTimeout(timer);
                    if (this.pendingActions.get(actionKey) === entry) {
                        this.pendingActions.delete(actionKey);
                    }
                    if (AppState.activeView !== 'webhookView') {
                        return;
                    }
                    const msg =
                        err && err.name === 'AbortError'
                            ? 'Save timed out.'
                            : 'Failed to reach controller.';
                    this.showRowMsg(trigger, eventName, msg, true);
                })
                .finally(() => {
                    if (saveBtn) {
                        saveBtn.disabled = false;
                    }
                });
        },

        testHook(trigger, eventName) {
            const key = this.rowKey(trigger, eventName);
            const testBtn = document.getElementById(`webhookTest_${key}`);
            this.clearRowMsg(trigger, eventName);

            const actionKey = `test_${key}`;
            const prev = this.pendingActions.get(actionKey);
            if (prev) {
                clearTimeout(prev.timer);
                prev.ctrl.abort();
                this.pendingActions.delete(actionKey);
            }

            const ctrl = new AbortController();
            const timer = setTimeout(() => ctrl.abort(), 4000);
            const entry = { ctrl, timer };
            this.pendingActions.set(actionKey, entry);
            if (testBtn) {
                testBtn.disabled = true;
            }

            fetch('/api/webhooks/test', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ trigger, event: eventName }),
                signal: ctrl.signal,
            })
                .then((resp) =>
                    resp
                        .json()
                        .catch(() => ({}))
                        .then((body) => ({ ok: resp.ok, status: resp.status, body }))
                )
                .then(({ ok, status, body }) => {
                    clearTimeout(timer);
                    if (this.pendingActions.get(actionKey) === entry) {
                        this.pendingActions.delete(actionKey);
                    }
                    if (!ok || !body || !body.ok) {
                        const msg =
                            body && typeof body.error === 'string' && body.error
                                ? body.error
                                : `Test failed (HTTP ${status}).`;
                        this.showRowMsg(trigger, eventName, msg, true);
                        return;
                    }
                    this.showRowMsg(trigger, eventName, 'Test queued.', false);
                    if (this.testRefreshTimer !== null) {
                        clearTimeout(this.testRefreshTimer);
                    }
                    this.testRefreshTimer = setTimeout(() => {
                        this.testRefreshTimer = null;
                        if (AppState.activeView === 'webhookView') {
                            this.refresh();
                        }
                    }, 3000);
                })
                .catch((err) => {
                    clearTimeout(timer);
                    if (this.pendingActions.get(actionKey) === entry) {
                        this.pendingActions.delete(actionKey);
                    }
                    if (AppState.activeView !== 'webhookView') {
                        return;
                    }
                    const msg =
                        err && err.name === 'AbortError'
                            ? 'Test request timed out.'
                            : 'Failed to reach controller.';
                    this.showRowMsg(trigger, eventName, msg, true);
                })
                .finally(() => {
                    if (testBtn) {
                        testBtn.disabled = false;
                    }
                });
        },
    };

    /* ====================================================================== *
     * 8. Application Bootstrap                                               *
     * ====================================================================== */

    document.addEventListener('DOMContentLoaded', () => {
        PowerControls.init();
        AmpControls.init();
        BlindTestController.init();
        OtaController.init();
        DiagController.init();
        WebhookController.init();
        AmpControls.syncBoostUi();
        Router.syncControlStates();
        WsClient.init();
    });
})();
