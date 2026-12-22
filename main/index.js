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

            const isBlindActive =
                targetViewId === 'abActiveView' || targetViewId === 'abxActiveView';

            const settingsLink = document.getElementById('openSettingsLink');
            if (settingsLink) {
                settingsLink.hidden = isBlindActive;
            }

            const enteringAbActive =
                targetViewId === 'abActiveView' && AppState.activeView !== 'abActiveView';
            const leavingAbActive =
                targetViewId !== 'abActiveView' && AppState.activeView === 'abActiveView';

            const changedView = AppState.activeView !== targetViewId;
            AppState.activeView = targetViewId;

            if (changedView) {
                window.scrollTo(0, 0);
            }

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
            const isUsbShutdown =
                AppState.power.state === POWER_STATE.SHUTTING_DOWN &&
                AppState.power.offDelayRemainingMs <= 0;
            const ampReady = AppState.wsConnected && AppState.usbConnected && !isUsbShutdown;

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
            UiSummary.render();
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
                            'USB Settle',
                            ` (${remSec}s)`
                        );
                    } else {
                        this.setBadgeLabel(badgeEl, 'status-standby', 'Standby (USB OFF)', '');
                    }
                    break;
                }
                case POWER_STATE.POWERING_ON:
                    this.setBadgeLabel(
                        badgeEl,
                        'status-pending',
                        'Waking Amp (USB)…',
                        ''
                    );
                    break;
                case POWER_STATE.SHUTTING_DOWN: {
                    const remSec = Math.max(
                        0,
                        Math.ceil((AppState.power.offDelayRemainingMs - elapsedSinceRx) / 1000)
                    );
                    if (remSec > 0) {
                        this.setBadgeLabel(
                            badgeEl,
                            'status-pending',
                            'Auto-Off Delay',
                            ` (${remSec}s)`
                        );
                    } else {
                        this.setBadgeLabel(badgeEl, 'status-pending', 'Shutting Down…', '');
                    }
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
                            'Waking Amp (USB)…',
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
                        this.setBadgeLabel(badgeEl, 'status-standby', 'Standby (USB OFF)', '');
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
            const captionEl = document.getElementById('boostCaption');
            if (captionEl) {
                captionEl.textContent = unlocked
                    ? 'Ceiling raised to +18 dB (this browser only)'
                    : '0 dB ceiling active';
            }
            const scaleMaxEl = document.getElementById('volumeScaleMax');
            if (scaleMaxEl) {
                scaleMaxEl.textContent = unlocked ? '+18' : '0';
            }
            this.syncSliderFill();
        },

        syncSliderFill() {
            /* Material track fill: CSS reads --f (0–1) for the active segment. */
            const slider = document.getElementById('volumeSlider');
            const min = parseFloat(slider.min);
            const max = parseFloat(slider.max);
            const val = parseFloat(slider.value);
            const frac = max > min ? (val - min) / (max - min) : 0;
            slider.style.setProperty('--f', String(Math.min(1, Math.max(0, frac))));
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
                this.flushVolumeSend(VOLUME_SOFT_MAX_DB);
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
            this.syncSliderFill();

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
                this.showClampHint('0.0 dB ceiling active. Turn on +18 dB Boost to raise above 0 dB.');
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
            firBtn.removeAttribute('aria-describedby');
            const detailEl = document.getElementById(`firDetail${presetNum}`);
            if (detailEl) {
                detailEl.textContent = '';
            }
            const scopeHintEl = document.getElementById(`firScopeHint${presetNum}`);
            if (scopeHintEl) {
                scopeHintEl.hidden = true;
            }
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
                    (usbOpen || AppState.power.relayOn) &&
                    AppState.power.state !== POWER_STATE.SHUTTING_DOWN
                        ? 'Waiting for DSP…'
                        : '--';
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
                        const detailEl = document.getElementById(`firDetail${presetNum}`);
                        if (detailEl) {
                            detailEl.textContent = desc.detail.replace(/^Preset \d FIR: /, '');
                        }
                        const scopeHintEl = document.getElementById(`firScopeHint${presetNum}`);
                        if (scopeHintEl) {
                            scopeHintEl.hidden = desc.empty;
                        }
                        if (desc.empty) {
                            firBtn.removeAttribute('aria-describedby');
                        } else {
                            firBtn.setAttribute('aria-describedby', `firScopeHint${presetNum}`);
                        }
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
                AppState.volume.isDragging = false;
                AppState.volume.pointerJustStarted = false;
                AppState.volume.ignoreEchoUntilMs = 0;
                AppState.volume.pendingSendDb = null;
                if (AppState.volume.throttleTimer !== null) {
                    clearTimeout(AppState.volume.throttleTimer);
                    AppState.volume.throttleTimer = null;
                }
                if (AppState.volume.echoSyncTimer !== null) {
                    clearTimeout(AppState.volume.echoSyncTimer);
                    AppState.volume.echoSyncTimer = null;
                }
                document.getElementById('volumeValue').textContent = '--.- dB';
                document.getElementById('volumeValue').classList.remove('volume-positive');
            }

            PowerControls.renderStatusBadge();
            UiSummary.render();
        },
    };

    /* ====================================================================== *
     * 4b. Material UI Summary (status line, chips, preset tile badges) and   *
     *     per-preset settings bottom sheet. Pure presentation: derives       *
     *     everything from AppState + the controls AmpControls already syncs. *
     * ====================================================================== */

    const UiSummary = {
        render() {
            const ampReady = AppState.wsConnected && AppState.usbConnected;
            const masked = ampReady && AppState.isIdentityMasked;
            const showDetail = ampReady && !masked;

            for (let preset = 1; preset <= 3; preset++) {
                const tagsEl = document.getElementById(`presetTags${preset}`);
                if (!tagsEl) {
                    continue;
                }
                const labels = [];
                if (showDetail) {
                    const sourceEl = document.getElementById(`source${preset}`);
                    const opt = sourceEl && sourceEl.options[sourceEl.selectedIndex];
                    if (opt) {
                        labels.push(opt.textContent);
                    }
                    if (document.getElementById(`eqBtn${preset}`).classList.contains('active')) {
                        labels.push('EQ');
                    }
                    if (AppState.presetFirOn[preset - 1]) {
                        labels.push('FIR');
                    }
                }
                const key = labels.join('|');
                if (tagsEl.dataset.key !== key) {
                    tagsEl.dataset.key = key;
                    tagsEl.textContent = '';
                    labels.forEach((text) => {
                        const tag = document.createElement('span');
                        tag.className = 'tag';
                        tag.textContent = text;
                        tagsEl.appendChild(tag);
                    });
                }
            }

            const subEl = document.getElementById('statusSub');
            if (subEl) {
                let sub = '';
                if (masked) {
                    sub = 'Blind test running — preset identity hidden';
                } else if (showDetail && AppState.currentPreset > 0) {
                    const parts = [`Preset ${AppState.currentPreset}`];
                    const code = document.getElementById('productCode').textContent;
                    if (code && code !== '--') {
                        parts.push(code);
                    }
                    const sourceEl = document.getElementById(`source${AppState.currentPreset}`);
                    const opt = sourceEl && sourceEl.options[sourceEl.selectedIndex];
                    if (opt) {
                        parts.push(opt.textContent);
                    }
                    sub = parts.join(' \u00B7 ');
                }
                subEl.textContent = sub;
            }

            this.mirrorChip('tempChip', 'tempChipText', 'deviceTemps', ampReady, null);
            this.mirrorChip('healthChip', 'healthChipText', 'dspHealth', ampReady, (srcEl) => {
                if (srcEl.classList.contains('health-fault')) {
                    return 'bad';
                }
                if (srcEl.classList.contains('health-warn')) {
                    return 'warn';
                }
                return srcEl.classList.contains('health-ok') ? 'good' : '';
            });

            const triggerChip = document.getElementById('triggerChip');
            if (triggerChip) {
                triggerChip.hidden = !AppState.wsConnected;
                triggerChip.classList.toggle(
                    'good',
                    AppState.wsConnected && AppState.power.activeTriggerPreset > 0
                );
            }

            if (!ampReady || masked) {
                PresetSheet.close();
            }
        },

        mirrorChip(chipId, textId, sourceId, visible, classFn) {
            const chipEl = document.getElementById(chipId);
            const textEl = document.getElementById(textId);
            const srcEl = document.getElementById(sourceId);
            if (!chipEl || !textEl || !srcEl) {
                return;
            }
            const text = srcEl.textContent;
            const show = visible && text !== '--' && text !== '';
            chipEl.hidden = !show;
            if (!show) {
                return;
            }
            textEl.textContent = text;
            chipEl.classList.remove('good', 'warn', 'bad');
            const cls = classFn ? classFn(srcEl) : '';
            if (cls) {
                chipEl.classList.add(cls);
            }
        },
    };

    const PresetSheet = {
        openPreset: 0,
        returnFocusEl: null,
        hideTimer: null,

        init() {
            document.querySelectorAll('[data-sheet]').forEach((btn) => {
                btn.addEventListener('click', () => {
                    this.open(parseInt(btn.getAttribute('data-sheet'), 10), btn);
                });
            });
            document.getElementById('presetSheetScrim').addEventListener('click', () => this.close());
            document.getElementById('presetSheetClose').addEventListener('click', () => this.close());
            document.addEventListener('keydown', (event) => {
                if (event.key === 'Escape' && this.openPreset) {
                    this.close();
                }
            });
        },

        /* While the sheet is open, the page behind it takes no focus or input. */
        setBackgroundInert(inert) {
            document.querySelectorAll('.app-topbar, main').forEach((el) => {
                el.inert = inert;
            });
        },

        open(preset, triggerEl) {
            if (!(preset >= 1 && preset <= 3)) {
                return;
            }
            const sheet = document.getElementById('presetSheet');
            const scrim = document.getElementById('presetSheetScrim');
            if (this.hideTimer !== null) {
                clearTimeout(this.hideTimer);
                this.hideTimer = null;
            }
            this.openPreset = preset;
            this.returnFocusEl = triggerEl || null;
            document.getElementById('presetSheetTitle').textContent = `Preset ${preset}`;
            sheet.querySelectorAll('.sheet-panel').forEach((panel) => {
                panel.hidden = panel.getAttribute('data-panel') !== String(preset);
            });
            this.setBackgroundInert(true);
            sheet.hidden = false;
            scrim.hidden = false;
            void sheet.offsetWidth; /* commit hidden=false before animating */
            sheet.classList.add('open');
            scrim.classList.add('open');
            const firstControl = document.getElementById(`source${preset}`);
            if (firstControl) {
                firstControl.focus({ preventScroll: true });
            }
        },

        close() {
            if (!this.openPreset) {
                return;
            }
            this.openPreset = 0;
            this.setBackgroundInert(false);
            const sheet = document.getElementById('presetSheet');
            const scrim = document.getElementById('presetSheetScrim');
            sheet.classList.remove('open');
            scrim.classList.remove('open');
            this.hideTimer = setTimeout(() => {
                this.hideTimer = null;
                sheet.hidden = true;
                scrim.hidden = true;
            }, 260);
            if (this.returnFocusEl && !this.returnFocusEl.disabled) {
                this.returnFocusEl.focus({ preventScroll: true });
            }
            this.returnFocusEl = null;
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
            const hadServerTest = AppState.serverTestMode !== BLIND_MODE.NONE;
            const onStaleResultsView =
                AppState.activeView === 'abResultsView' ||
                AppState.activeView === 'abxResultsView';
            if (hadServerTest || onStaleResultsView) {
                AppState.serverTestMode = BLIND_MODE.NONE;
                AppState.isTestSwitching = false;
                AppState.isSegmentLiked = false;
                AppState.isUnmutedAbRunning = false;
                this.stopTimer();
                if (
                    AppState.activeView !== 'abControlView' &&
                    AppState.activeView !== 'abxControlView'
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

            const navPolicy = {
                canAutoSwitchRunning: true,
                canAutoSwitchIdle: stateChanged,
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
            AppState.volume.isDragging = false;
            AppState.volume.pointerJustStarted = false;
            AppState.volume.ignoreEchoUntilMs = 0;
            AppState.volume.pendingSendDb = null;
            if (AppState.volume.throttleTimer !== null) {
                clearTimeout(AppState.volume.throttleTimer);
                AppState.volume.throttleTimer = null;
            }
            if (AppState.volume.echoSyncTimer !== null) {
                clearTimeout(AppState.volume.echoSyncTimer);
                AppState.volume.echoSyncTimer = null;
            }
            if (AppState.power.ecoRevertTimer !== null) {
                clearTimeout(AppState.power.ecoRevertTimer);
                AppState.power.ecoRevertTimer = null;
            }
            for (let i = 0; i < AppState.sourceRevertTimers.length; i++) {
                if (AppState.sourceRevertTimers[i] !== null) {
                    clearTimeout(AppState.sourceRevertTimers[i]);
                    AppState.sourceRevertTimers[i] = null;
                }
            }
            AppState.firCapable = true;
            AppState.isIdentityMasked = false;
            AppState.ampChannels = 0;
            AppState.currentPreset = 0;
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
            AppState.power.activeTriggerPreset = 0;
            PowerControls.renderStatusBadge();
            PowerControls.renderVbusFault();
            PowerControls.renderCrashLockout();
            [1, 2, 3].forEach((preset) => {
                const pBtn = document.getElementById(`preset${preset}`);
                if (pBtn) {
                    setPressedState(pBtn, false);
                    pBtn.removeAttribute('title');
                }
                const eqBtn = document.getElementById(`eqBtn${preset}`);
                if (eqBtn) {
                    setPressedState(eqBtn, false);
                }
                AmpControls.resetFirButton(preset, `Preset ${preset} FIR`);
            });
            const muteBtn = document.getElementById('muteBtn');
            if (muteBtn) {
                setPressedState(muteBtn, false);
            }
            const triggerEl = document.getElementById('triggerStatusBadge');
            if (triggerEl) {
                triggerEl.classList.remove('active');
                triggerEl.textContent = '12V Trigger: --';
            }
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
            UiSummary.render();

            this.scheduleReconnect();
        },

        scheduleReconnect() {
            if (this.reconnectTimer !== null) {
                return;
            }
            const jitter = Math.floor(Math.random() * 400);
            const delay = this.backoffMs + jitter;
            this.backoffMs = Math.min(WS_RECONNECT_MAX_MS, this.backoffMs * 2);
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
     * 8. Application Bootstrap                                               *
     * ====================================================================== */

    document.addEventListener('DOMContentLoaded', () => {
        PowerControls.init();
        AmpControls.init();
        BlindTestController.init();
        PresetSheet.init();
        const hostLabel = document.getElementById('hostLabel');
        if (hostLabel) {
            hostLabel.textContent = window.location.host;
        }
        AmpControls.syncBoostUi();
        Router.syncControlStates();
        WsClient.init();
    });
})();
