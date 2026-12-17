/**
 * 360Central Frontend Application (`static/app.js`)
 * Single-page controller managing:
 *  - Discover (Internet Archive search, lazy file loading, side-docked download & destination picker)
 *  - Unified Library (Xbox 360 GOD/XBLA/DLC/TU, Original Xbox, Salvia ROMs & background cover hydration)
 *  - Local Import Queue (ISO/archive inspection, GOD conversion & target deployment)
 *  - Playable Drive Builder (FAT32 format, BadBuilder exploit, Apps/Aurora, Apps/Salvia, HddX compat)
 *  - Profile Modals (Download History, Paths & Target settings, Auto-Map All)
 */

class Central360 {
    constructor() {
        this.activeView = 'discover';
        this.searchType = 'all';
        this.lastSearchConsole = 'all';
        this.consoleConfig = window.CONSOLE_CONFIG || {};
        this.downloadFolders = {};
        this.targetSettings = null;
        this.targetMode = 'local';
        this.downloadHistory = [];
        this.libraryItems = [];
        this._libraryByAssetKey = new Map();
        this._libraryFiltered = [];
        this._libraryRenderedCount = 0;
        this._libraryChunkSize = 60;
        this._libraryObserver = null;
        this._librarySearchTimer = null;
        this._libraryLoadInFlight = false;
        this._libraryLoadQueued = false;
        this._libraryLoadQueuedForce = false;
        this._libraryThrottleTimer = null;
        this._lastLibraryAutoRefresh = 0;
        this._libraryScanPollTimer = null;
        this._libraryScanVersion = 0;
        this._prefetchedAssetKeys = new Set();
        this.selectedLibraryItem = null;

        this.selectedItems = new Map(); // identifier -> Map(filename -> { console, searchConsole, size })
        this.loadedItemFiles = new Map();
        this.loadedArchiveContents = new Map(); // `${identifier}::${archive}` -> state
        this.currentModalIdentifier = null;
        this.currentDownloadTask = null;
        this.pollInterval = null;
        this._startingDownload = false;
        this._uniqueExtMap = null;
        this._filterTimers = {};
        this._archiveFilterTimers = {};
        this._modalFilterTimer = null;
        this._searchRequestSeq = 0;
        this.assetCacheBust = 0;
        this.searchResultTitles = new Map();
        this.pendingDownloadList = null;
        this.pendingDownloadFromModal = false;
        this._assetPollTimer = null;
        this._hydratedAssetKeys = new Set();

        // AI Assistant state (toggled OFF by default)
        this.aiSettings = { enabled: false, provider: 'lmstudio', base_url: 'http://127.0.0.1:1234/v1', api_key: '', model: '', temperature: 0.2, max_steps: 8, auto_sort_fallback: true };
        this.aiRunId = null;
        this.aiPollTimer = null;
        this.aiEventSource = null;
        this.aiChatHistory = [];
        this.aiChatMessages = [];
        this._activeAiMsgId = null;

        // Unified Download Queue state
        this.queueItems = [];
        this.queuePaused = false;
        this.queueFilterStatus = 'all';
        this.queuePollTimer = null;
        this._notifiedQueueIds = new Set();

        // Import queue state
        this.importQueue = [];
        this.importJobId = null;
        this.importPoll = null;

        // 360Central Xbox 360 Dashboard (XDK Build & Deploy) state
        this.dashToolchain = null;
        this.dashBuildJobId = null;
        this.dashBuildPoll = null;

        this.init();
    }

    async _parseJson(res) {
        if (res.status === 401) {
            window.location.href = '/login';
            throw new Error('Session expired — redirecting to login...');
        }
        const text = await res.text();
        if (!text || !text.trim()) {
            if (!res.ok) throw new Error(`Server error (HTTP ${res.status})`);
            return {};
        }
        try {
            return JSON.parse(text);
        } catch (_) {
            const snippet = text.replace(/<[^>]+>/g, ' ').replace(/\s+/g, ' ').trim().slice(0, 120);
            throw new Error(
                `Server returned non-JSON response (HTTP ${res.status})${snippet ? ': ' + snippet : ''}`
            );
        }
    }

    async init() {
        if (Object.keys(this.consoleConfig).length === 0) {
            await this.loadConsoleConfig();
        }
        this.bindEvents();
        await Promise.all([this.loadPathsAndTarget(), this.loadAiSettings()]);
        this.updateActiveDestIndicator();
        this.loadLibrary();
        this.loadDownloadHistory(true);
        this.loadQueue();
        this.loadCompanionServerConfig();
        this.maybeShowFirstUseGuide();
    }

    async loadConsoleConfig() {
        try {
            const res = await fetch('/api/console-config');
            if (res.ok) {
                const data = await this._parseJson(res);
                this.consoleConfig = data.consoles || {};
            }
        } catch (err) {
            console.error('Failed to load console config:', err);
        }
    }

    bindEvents() {
        // Brand Home & Workspace Tab Navigation
        document.getElementById('brandHomeBtn')?.addEventListener('click', () => {
            this.switchView('discover');
        });
        document.querySelectorAll('.nav-tab').forEach(btn => {
            btn.addEventListener('click', () => {
                this.switchView(btn.dataset.view);
            });
        });

        // Header Queue pill + Queue tab controls
        document.getElementById('headerQueueChip')?.addEventListener('click', () => this.switchView('queue'));
        document.getElementById('openQueueFromDiscoverBtn')?.addEventListener('click', () => this.switchView('queue'));
        document.getElementById('discoverPauseQueueBtn')?.addEventListener('click', () => this.toggleGlobalQueuePause());
        document.getElementById('queuePauseResumeBtn')?.addEventListener('click', () => this.toggleGlobalQueuePause());
        document.getElementById('queueClearFinishedBtn')?.addEventListener('click', () => this.clearFinishedQueue());
        document.getElementById('queueClearAllBtn')?.addEventListener('click', () => this.clearAllQueue());
        document.getElementById('queueFilterInput')?.addEventListener('input', () => this.renderQueue());
        document.querySelectorAll('[data-queue-filter]').forEach(btn => {
            btn.addEventListener('click', () => {
                document.querySelectorAll('[data-queue-filter]').forEach(b => b.classList.remove('active'));
                btn.classList.add('active');
                this.queueFilterStatus = btn.dataset.queueFilter || 'all';
                this.renderQueue();
            });
        });
        document.getElementById('queueList')?.addEventListener('click', (e) => this.handleQueueClick(e));

        // Profile menu
        const profileMenu = document.getElementById('profileMenu');
        const profileTrigger = document.getElementById('profileTrigger');
        profileTrigger.addEventListener('click', (e) => {
            e.stopPropagation();
            const isOpen = profileMenu.classList.toggle('open');
            profileTrigger.setAttribute('aria-expanded', String(isOpen));
        });
        document.addEventListener('click', (e) => {
            if (!profileMenu.contains(e.target)) this.closeProfileMenu();
        });
        document.getElementById('openQuickStartHeaderBtn')?.addEventListener('click', () => {
            this.startQuickStartTour(true);
        });
        document.getElementById('openQuickStartBtn')?.addEventListener('click', () => {
            this.closeProfileMenu();
            this.startQuickStartTour(true);
        });
        document.getElementById('tourSkipBtn')?.addEventListener('click', () => this.endQuickStartTour());
        document.getElementById('tourBackdropClick')?.addEventListener('click', () => this.endQuickStartTour());
        document.getElementById('tourBackBtn')?.addEventListener('click', () => this.stepQuickStartTour(-1));
        document.getElementById('tourNextBtn')?.addEventListener('click', () => this.stepQuickStartTour(1));
        document.getElementById('openHistoryBtn').addEventListener('click', () => {
            this.closeProfileMenu();
            this.openHistoryModal();
        });
        document.getElementById('openPathsBtn').addEventListener('click', () => {
            this.closeProfileMenu();
            this.openPathsModal();
        });
        document.getElementById('openAiSettingsBtn')?.addEventListener('click', () => {
            this.closeProfileMenu();
            this.openAiSettingsModal();
        });
        document.getElementById('headerTargetChip')?.addEventListener('click', () => this.openPathsModal());
        document.getElementById('aiQuickSettingsBtn')?.addEventListener('click', () => this.openAiSettingsModal());
        document.getElementById('aiSetupOpenSettingsBtn')?.addEventListener('click', () => this.openAiSettingsModal());

        // AI Settings modal controls
        document.getElementById('aiEnabledToggle')?.addEventListener('change', (e) => {
            this.updateAiModalSummary(e.target.checked);
        });
        document.querySelectorAll('[data-ai-preset]').forEach(btn => {
            btn.addEventListener('click', () => this.applyAiPreset(btn.dataset.aiPreset));
        });
        document.getElementById('aiTestModelsBtn')?.addEventListener('click', () => this.testAndLoadAiModels());
        document.getElementById('aiModelSelect')?.addEventListener('change', (e) => {
            if (e.target.value) document.getElementById('aiModelInput').value = e.target.value;
        });
        document.getElementById('saveAiSettingsBtn')?.addEventListener('click', () => this.saveAiSettings());

        // AI Chat composer, starter cards, action links & Library shortcut
        document.getElementById('aiRunBtn')?.addEventListener('click', () => this.runAiPrompt());
        const aiInput = document.getElementById('aiPromptInput');
        if (aiInput) {
            aiInput.addEventListener('keydown', (e) => {
                if (e.key === 'Enter' && !e.shiftKey) {
                    e.preventDefault();
                    this.runAiPrompt();
                }
            });
            aiInput.addEventListener('input', () => this.autoResizeAiInput());
        }
        document.getElementById('aiCancelBtn')?.addEventListener('click', () => this.cancelAiRun());
        document.getElementById('aiClearChatBtn')?.addEventListener('click', () => this.clearAiChat());
        document.getElementById('aiChatMessages')?.addEventListener('click', (e) => {
            const chip = e.target.closest('.ai-chip-btn[data-ai-prompt]');
            if (chip) {
                this.runAiPrompt(chip.dataset.aiPrompt);
                return;
            }
            const gotoBtn = e.target.closest('[data-goto-view]');
            if (gotoBtn) {
                this.switchView(gotoBtn.dataset.gotoView);
            }
        });
        document.getElementById('aiSortLibraryBtn')?.addEventListener('click', () => this.runInlineLibrarySort());
        document.getElementById('quickPathsBtn').addEventListener('click', () => this.openPathsModal());

        // Discover search
        document.getElementById('searchBtn').addEventListener('click', () => this.performSearch(1));
        document.getElementById('searchInput').addEventListener('keydown', (e) => {
            if (e.key === 'Enter') this.performSearch(1);
        });
        document.getElementById('consoleFilter').addEventListener('change', (e) => {
            const newConsole = e.target.value || 'all';
            this.lastSearchConsole = newConsole;
            this.deselectAll();
            this.loadedItemFiles.clear();
            this.loadedArchiveContents.clear();
            document.querySelectorAll('#resultsContainer .result-files').forEach(div => {
                div.style.display = 'none';
                div.innerHTML = '';
            });
            document.querySelectorAll('#resultsContainer .expand-arrow').forEach(arr => {
                arr.innerHTML = '&#9660;';
            });
            this.updateActiveDestIndicator();
        });
        const autoSortDiscover = document.getElementById('discoverAutoSortToggle');
        if (autoSortDiscover) {
            autoSortDiscover.addEventListener('change', async (e) => {
                const enabled = e.target.checked;
                const modalCb = document.getElementById('optAutoSortAll');
                if (modalCb) modalCb.checked = enabled;
                if (this.targetSettings) this.targetSettings.auto_sort_all_consoles = enabled;
                this.updateActiveDestIndicator();
                try {
                    await fetch('/api/target/config', {
                        method: 'POST',
                        headers: { 'Content-Type': 'application/json' },
                        body: JSON.stringify({ auto_sort_all_consoles: enabled })
                    });
                } catch (err) {
                    console.error('Failed to persist auto-sort preference:', err);
                }
            });
        }

        document.querySelectorAll('.search-mode-tabs .mode-btn').forEach(btn => {
            btn.addEventListener('click', () => {
                const mode = btn.dataset.mode || 'all';
                this.searchType = mode;
                document.querySelectorAll('.search-mode-tabs .mode-btn').forEach(b => {
                    b.classList.toggle('active', b.dataset.mode === mode);
                });
                const q = document.getElementById('searchInput').value.trim();
                const c = document.getElementById('consoleFilter').value;
                if (q || c !== 'all') this.performSearch(1);
            });
        });

        document.querySelectorAll('.hint-btn').forEach(btn => {
            btn.addEventListener('click', () => {
                document.getElementById('consoleFilter').value = btn.dataset.console;
                document.getElementById('searchInput').value = '';
                this.updateActiveDestIndicator();
                this.performSearch(1);
            });
        });

        // Discover selection & side-docked download
        document.getElementById('selectAllBtn').addEventListener('click', () => this.selectAllLoaded());
        document.getElementById('deselectAllBtn').addEventListener('click', () => this.deselectAll());
        document.getElementById('floatingClearBtn')?.addEventListener('click', () => this.deselectAll());
        document.getElementById('downloadBtn').addEventListener('click', () => this.openDownloadConfirmModal(null, false));
        document.getElementById('modalDownloadBtn').addEventListener('click', () => this.startModalDownload());
        document.getElementById('dlTargetSelect')?.addEventListener('change', () => this.updateDownloadConfirmHint());
        document.getElementById('confirmStartDownloadBtn')?.addEventListener('click', () => this.confirmStartDownload());
        document.getElementById('cancelDownloadBtn').addEventListener('click', () => this.cancelCurrentDownload());
        document.getElementById('closeDownloadBtn').addEventListener('click', () => {
            document.getElementById('downloadSection').style.display = 'none';
        });

        document.getElementById('pagination').addEventListener('click', (e) => {
            const btn = e.target.closest('.page-btn[data-page]');
            if (btn && !btn.disabled) this.performSearch(Number(btn.dataset.page));
        });

        const resultsContainer = document.getElementById('resultsContainer');
        resultsContainer.addEventListener('click', (e) => this.handleResultsClick(e));
        resultsContainer.addEventListener('change', (e) => this.handleResultsChange(e));
        resultsContainer.addEventListener('input', (e) => this.handleResultsInput(e));

        const modalBody = document.getElementById('modalBody');
        modalBody.addEventListener('change', (e) => this.handleModalChange(e));
        modalBody.addEventListener('input', (e) => this.handleModalInput(e));
        modalBody.addEventListener('click', (e) => this.handleModalClick(e));

        // Unified Library events
        document.getElementById('refreshLibraryBtn').addEventListener('click', () => this.loadLibrary(true, true));
        document.getElementById('reloadCoversBtn')?.addEventListener('click', () => this.reloadLibraryCovers());
        document.getElementById('libSearchInput').addEventListener('input', () => {
            clearTimeout(this._librarySearchTimer);
            this._librarySearchTimer = setTimeout(() => this.renderLibrary(), 120);
        });
        document.getElementById('libCategoryFilter').addEventListener('change', () => this.renderLibrary());
        document.getElementById('libraryGrid').addEventListener('click', (e) => {
            const loadMoreBtn = e.target.closest('#libraryLoadMoreBtn');
            if (loadMoreBtn) {
                this._appendNextLibraryChunk();
                return;
            }
            const card = e.target.closest('.lib-card');
            if (card) this.openLibraryItemModal(card.dataset.itemId);
        });
        document.getElementById('libModalBody').addEventListener('click', (e) => {
            const addonsBtn = e.target.closest('[data-lib-addons]');
            if (addonsBtn && this.selectedLibraryItem) {
                this.closeModal('libraryItemModal');
                this.openXbox360AddonsModal(
                    this.selectedLibraryItem.title || '',
                    this.selectedLibraryItem.title_id || '',
                    this.selectedLibraryItem.media_id || ''
                );
                return;
            }
            const btn = e.target.closest('[data-lib-del]');
            if (btn) {
                const paths = [btn.dataset.libDel];
                if (btn.dataset.libDelData) paths.push(btn.dataset.libDelData);
                this.deleteLibraryPaths(this.selectedLibraryItem?.source || 'target', paths, btn.dataset.libDelLabel || 'file');
            }
        });
        document.getElementById('libModalDeleteAllBtn').addEventListener('click', () => this.deleteSelectedLibraryItem());

        // Import / Deploy events
        document.getElementById('importAddPathBtn').addEventListener('click', () => this.addManualImportPath());
        document.getElementById('importPathInput').addEventListener('keydown', (e) => {
            if (e.key === 'Enter') this.addManualImportPath();
        });
        document.getElementById('importPickFilesBtn').addEventListener('click', () => this.pickImportInputs('files'));
        document.getElementById('importPickFolderBtn').addEventListener('click', () => this.pickImportInputs('folder'));
        document.getElementById('importClearBtn').addEventListener('click', () => {
            this.importQueue = [];
            this.renderImportQueue();
        });
        document.getElementById('importDeployBtn').addEventListener('click', () => this.startImportDeploy());
        document.getElementById('importCancelBtn').addEventListener('click', () => this.cancelImportDeploy());
        document.getElementById('importQueueList').addEventListener('click', (e) => {
            const rm = e.target.closest('[data-rm-import]');
            if (rm) {
                this.importQueue.splice(Number(rm.dataset.rmImport), 1);
                this.renderImportQueue();
            }
        });
        document.getElementById('importQueueList').addEventListener('input', (e) => {
            if (e.target.classList.contains('queue-title-input')) {
                const idx = Number(e.target.dataset.queueIdx);
                if (this.importQueue[idx]) this.importQueue[idx].title = e.target.value.trim();
            }
        });

        // Drive Builder sub-tab switcher (Playable Drive & BIOS | 360 Dashboard & Salvia | Companion & Audio/Video | Original Xbox HddX)
        document.querySelectorAll('.builder-subtab').forEach(btn => {
            btn.addEventListener('click', () => {
                this.switchBuilderSubtab(btn.dataset.builderTab || 'drive');
            });
        });

        // Drive Builder & OG HddX events
        document.getElementById('drvBrowseBtn').addEventListener('click', async () => {
            const p = await this.browseFolderForInput(document.getElementById('drvPath'), null, { prefer_volumes: true });
            if (p) this.inspectBuilderDrive();
        });
        document.getElementById('drvDetectedVolumes').addEventListener('click', (e) => {
            const btn = e.target.closest('[data-drive-path]');
            if (!btn) return;
            document.getElementById('drvPath').value = btn.dataset.drivePath;
            this.inspectBuilderDrive();
            this.loadSalviaBridgeStatus();
        });
        document.getElementById('drvInspectBtn').addEventListener('click', () => this.inspectBuilderDrive());
        document.getElementById('drvFormatFirst').addEventListener('change', (e) => {
            const armed = e.target.checked;
            document.getElementById('drvFormatConfirmWrap').style.display = armed ? 'block' : 'none';
            document.getElementById('drvFormatBox')?.classList.toggle('armed', armed);
            if (!armed) document.getElementById('drvFormatConfirmInput').value = '';
            this._updateFormatAdminHint();
        });
        document.querySelectorAll('[data-pick-zip]').forEach(btn => {
            btn.addEventListener('click', async () => {
                const inp = document.getElementById(btn.dataset.pickZip);
                const paths = await this.pickFilesRaw('zip');
                if (paths.length > 0 && inp) inp.value = paths[0];
            });
        });
        document.getElementById('drvBuildBtn').addEventListener('click', () => this.runDriveBuilder());
        document.getElementById('ogCheckStatusBtn').addEventListener('click', () => this.checkOgCompatStatus());
        document.getElementById('ogDeployCompatBtn').addEventListener('click', () => this.installOgCompat());
        document.getElementById('drvCleanSuBtn').addEventListener('click', () => this.cleanSystemUpdates());

        // 360Central Xbox 360 Dashboard (XDK Build, Deploy, Replace Aurora & Cover Sync) events
        document.getElementById('dashCheckToolchainBtn')?.addEventListener('click', () => this.loadDashboardToolchain());
        document.getElementById('dashBuildXexBtn')?.addEventListener('click', () => this.startDashboardBuild());
        document.getElementById('dashDeployDashBtn')?.addEventListener('click', () => this.deployDashboardToDrive());
        document.getElementById('dashInspectMigrationBtn')?.addEventListener('click', () => this.inspectAuroraMigration());
        document.getElementById('dashReplaceAuroraBtn')?.addEventListener('click', () => this.replaceAuroraWith360Central());
        document.getElementById('dashRestoreAuroraBtn')?.addEventListener('click', () => this.restoreAuroraDashboard());
        document.getElementById('companionToggleBtn')?.addEventListener('click', () => this.toggleCompanionServer());
        document.getElementById('companionRegenPinBtn')?.addEventListener('click', () => this.regenerateCompanionPin());
        document.getElementById('companionSyncWishlistBtn')?.addEventListener('click', () => this.syncCompanionWishlist());
        document.getElementById('builderOpenStreamShortcutBtn')?.addEventListener('click', () => {
            this.switchView('stream');
        });
        document.getElementById('companionAutoFindXboxBtn')?.addEventListener('click', () => this.autoFindXboxOnLan('companion'));
        document.getElementById('streamListenAudioBtn')?.addEventListener('click', () => this.toggleWebAudioPlayback());
        document.getElementById('streamAudioModeSelect')?.addEventListener('change', async () => {
            if (this._audioPlayActive) {
                this.stopWebAudioPlayback();
                await this.toggleWebAudioPlayback();
            }
        });
        document.getElementById('streamVideoQualitySelect')?.addEventListener('change', (e) => {
            this.updateStreamPcQuality(e.target.value === '720p');
        });
        document.getElementById('streamMuteAudioBtn')?.addEventListener('click', () => this.toggleWebAudioMute());
        document.getElementById('streamVolumeSlider')?.addEventListener('input', (e) => this.setWebAudioVolume(Number(e.target.value) / 100));
        document.getElementById('streamToggleVideoBtn')?.addEventListener('click', () => this.toggleStreamVideoFeed());
        document.getElementById('streamObsToggleBtn')?.addEventListener('click', () => this.toggleObsStreamSource());
        document.getElementById('streamFullscreenVideoBtn')?.addEventListener('click', () => {
            const cvs = document.getElementById('streamVideoCanvas');
            const img = document.getElementById('streamVideoImg');
            const target = (cvs && cvs.style.display !== 'none') ? cvs : img;
            target?.requestFullscreen?.();
        });
        document.querySelectorAll('[data-copy-input]').forEach(btn => {
            btn.addEventListener('click', () => {
                const inp = document.getElementById(btn.dataset.copyInput);
                if (!inp || !inp.value) return;
                navigator.clipboard?.writeText(inp.value).catch(() => {
                    inp.select();
                    document.execCommand('copy');
                });
                const prev = btn.textContent;
                btn.textContent = 'Copied!';
                setTimeout(() => { btn.textContent = prev; }, 1400);
            });
        });
        document.getElementById('btPadToggleBtn')?.addEventListener('click', () => this.toggleBtControllerBridge());
        document.getElementById('btPadAutoFindBtn')?.addEventListener('click', () => this.autoFindXboxOnLan('btpad'));
        document.getElementById('ftpAutoFindBtn')?.addEventListener('click', () => this.autoFindXboxOnLan('ftp'));

        // History modal
        document.getElementById('historyFilterInput').addEventListener('input', () => this.renderDownloadHistory());
        document.getElementById('historyStatusFilter').addEventListener('change', () => this.renderDownloadHistory());
        document.getElementById('refreshHistoryBtn').addEventListener('click', () => this.loadDownloadHistory(false));
        document.getElementById('clearHistoryBtn').addEventListener('click', () => this.clearDownloadHistory());
        document.getElementById('historyList').addEventListener('click', (e) => this.handleHistoryClick(e));

        // Paths & Target modal
        document.querySelectorAll('[data-target-mode]').forEach(btn => {
            btn.addEventListener('click', () => this.setTargetMode(btn.dataset.targetMode));
        });
        document.getElementById('targetBrowseBtn').addEventListener('click', () => {
            this.browseFolderForInput(document.getElementById('targetLocalPath'), null, { prefer_volumes: true });
        });
        document.getElementById('targetDetectedVolumes').addEventListener('click', (e) => {
            const btn = e.target.closest('[data-drive-path]');
            if (!btn) return;
            document.getElementById('targetLocalPath').value = btn.dataset.drivePath;
        });
        document.getElementById('targetMapAllBtn').addEventListener('click', () => this.autoMapAllPaths());
        document.getElementById('targetConnectBtn').addEventListener('click', () => this.connectTarget());
        document.getElementById('ftpConnectBtn').addEventListener('click', () => this.connectTarget());
        document.getElementById('saveTargetOptsBtn').addEventListener('click', () => this.saveTargetOptions());

        document.getElementById('settingsFilterInput').addEventListener('input', (e) => {
            this.renderDownloadFolderSettings(this.downloadFolders, e.target.value);
        });
        const settingsGrid = document.getElementById('settingsGrid');
        settingsGrid.addEventListener('click', (e) => this.handleSettingsClick(e));
        settingsGrid.addEventListener('keydown', (e) => {
            if (e.key === 'Enter' && e.target.classList.contains('setting-path')) {
                this.saveFolder(e.target.dataset.console, e.target.value.trim());
            }
        });

        // Modal close (backdrop, buttons, Escape)
        document.querySelectorAll('.modal').forEach(modal => {
            modal.addEventListener('click', (e) => {
                if (e.target === modal) this.closeModal(modal.id);
            });
        });
        document.querySelectorAll('[data-close-modal]').forEach(btn => {
            btn.addEventListener('click', () => this.closeModal(btn.dataset.closeModal));
        });
        document.addEventListener('keydown', (e) => {
            if (e.key === 'Escape') {
                this.closeProfileMenu();
                document.querySelectorAll('.modal.active').forEach(m => m.classList.remove('active'));
            }
        });
    }

    switchView(viewName) {
        this.activeView = viewName;
        document.querySelectorAll('.nav-tab').forEach(b => {
            const isActive = b.dataset.view === viewName;
            b.classList.toggle('active', isActive);
            b.setAttribute('aria-selected', String(isActive));
        });
        const map = {
            discover: 'viewDiscover',
            ai: 'viewAiChat',
            queue: 'viewQueue',
            library: 'viewLibrary',
            import: 'viewImport',
            stream: 'viewStream',
            builder: 'viewBuilder',
        };

        Object.entries(map).forEach(([k, id]) => {
            const el = document.getElementById(id);
            if (el) el.style.display = k === viewName ? 'flex' : 'none';
        });
        const dock = document.getElementById('floatingDownloadDock');
        if (dock) dock.style.display = viewName === 'discover' ? 'flex' : 'none';
        if (viewName === 'ai') {
            this.applyAiUiState();
            const inp = document.getElementById('aiPromptInput');
            if (inp && this.aiSettings?.enabled && this.aiSettings?.model) {
                setTimeout(() => inp.focus(), 40);
            }
            this.scrollAiChatToBottom(false);
        }
        if (viewName === 'queue') {
            this.loadQueue();
        }
        if (viewName === 'library') {
            this.loadLibrary();
        } else {
            this.stopAssetPoll();
        }
        if (viewName === 'stream') {
            this.loadCompanionServerConfig();
            this.loadStreamReceiverStatus();
        }
        if (viewName === 'builder') {
            this.loadDetectedDrives();
            this.loadDashboardToolchain();
            this.checkActiveDriveBuild();
        }
    }

    closeProfileMenu() {
        document.getElementById('profileMenu')?.classList.remove('open');
        document.getElementById('profileTrigger')?.setAttribute('aria-expanded', 'false');
    }

    openModal(modalId) {
        document.getElementById(modalId)?.classList.add('active');
    }

    closeModal(modalId) {
        document.getElementById(modalId)?.classList.remove('active');
    }

    showNoticePopup(title, items) {
        if (!items || items.length === 0) return;
        document.getElementById('noticeModalTitle').textContent = title;
        document.getElementById('noticeModalBody').innerHTML = `
            <ul class="notice-list">
                ${items.map(msg => `<li>${this.escapeHtml(msg)}</li>`).join('')}
            </ul>
        `;
        this.openModal('noticeModal');
    }

    updateActiveDestIndicator() {
        const filterVal = document.getElementById('consoleFilter')?.value || 'all';
        const textEl = document.getElementById('activeDestText');
        const toggleWrap = document.getElementById('autoSortToggleWrap');
        if (toggleWrap) toggleWrap.style.display = filterVal === 'all' ? 'inline-flex' : 'none';
        if (!textEl) return;

        const downloadsDefault = this.downloadFolders['all'] || 'Downloads';

        if (filterVal === 'all') {
            const autoSort = document.getElementById('discoverAutoSortToggle')?.checked !== false;
            textEl.textContent = autoSort ? `Auto-sort (other → ${downloadsDefault})` : downloadsDefault;
            textEl.title = autoSort
                ? `Single-console files auto-sort to their console folder; unspecified files (like .zip) go to ${downloadsDefault}`
                : `All downloads save to ${downloadsDefault}`;
        } else if (filterVal === 'xbox360') {
            const p = this.downloadFolders['xbox360'] || 'Games Xbox360';
            textEl.textContent = p;
            textEl.title = p;
        } else if (filterVal === 'xbox_og') {
            const p = this.downloadFolders['xbox_og'] || 'Games Xbox';
            textEl.textContent = p;
            textEl.title = p;
        } else {
            const custom = this.downloadFolders[filterVal];
            const romsRoot = this.downloadFolders['roms_root'];
            const sub = this.consoleConfig[filterVal]?.folder || filterVal;
            const resolved = custom || (romsRoot ? `${romsRoot}/${sub}` : `Apps/Salvia/roms/${sub}`);
            textEl.textContent = resolved;
            textEl.title = resolved;
        }
    }

    // ============ DISCOVER (SEARCH & DOWNLOAD) ============

    getActiveSearchConsole() {
        return document.getElementById('consoleFilter')?.value || this.lastSearchConsole || 'all';
    }

    async performSearch(page = 1) {
        const query = document.getElementById('searchInput').value.trim();
        const consoleVal = document.getElementById('consoleFilter').value;
        if (!query && consoleVal === 'all') {
            this.showNoticePopup('Search Required', ['Enter a search term or pick a console first.']);
            return;
        }

        const consoleChanged = consoleVal !== this.lastSearchConsole;
        if (page === 1 || consoleChanged) {
            this.selectedItems.clear();
            this.searchResultTitles.clear();
            this.updateDownloadButton();
            this.updateModalDownloadButton();
        }

        const reqSeq = ++this._searchRequestSeq;
        this.lastSearchConsole = consoleVal;
        this.loadedItemFiles.clear();

        document.getElementById('resultsSection').style.display = 'block';
        document.getElementById('resultsContainer').innerHTML = '<div class="loading-box"><span class="spinner"></span><p>Searching Internet Archive...</p></div>';

        try {
            const response = await fetch('/api/search', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ query, console: consoleVal, search_type: this.searchType, page, limit: 25 })
            });
            if (reqSeq !== this._searchRequestSeq) return;
            const data = await this._parseJson(response);
            if (reqSeq !== this._searchRequestSeq) return;
            if (!response.ok) throw new Error(data.error || 'Search failed');
            this.renderResults(data);
        } catch (error) {
            if (reqSeq !== this._searchRequestSeq) return;
            document.getElementById('resultsContainer').innerHTML = `<div class="error-box"><p>${this.escapeHtml(error.message)}</p></div>`;
        }
    }

    renderResults(data) {
        const resultsContainer = document.getElementById('resultsContainer');
        document.getElementById('resultsCount').textContent = `${(data.total || 0).toLocaleString()} results`;
        const consoleName = data.console && data.console !== 'all' ? (this.consoleConfig[data.console]?.name || data.console) : '';
        document.getElementById('resultsQuery').textContent = [data.query ? `"${data.query}"` : '', consoleName].filter(Boolean).join(' • ');

        if (!data.items || data.items.length === 0) {
            resultsContainer.innerHTML = '<div class="empty-box"><p>No matching results found.</p></div>';
            document.getElementById('pagination').innerHTML = '';
            return;
        }

        data.items.forEach(it => {
            if (it.identifier && it.title) this.searchResultTitles.set(it.identifier, it.title);
        });
        resultsContainer.innerHTML = data.items.map(item => {
            const idAttr = this.escapeHtml(item.identifier);
            const selectedCount = this.selectedItems.get(item.identifier)?.size || 0;
            const fcText = item.file_count >= 0 ? item.file_count.toLocaleString() : '—';
            return `
                <div class="result-item ${item.is_pack ? 'result-pack' : ''}" data-identifier="${idAttr}">
                    <div class="result-header" data-action="toggle-expand" data-identifier="${idAttr}">
                        <input type="checkbox" class="result-checkbox" data-identifier="${idAttr}" ${selectedCount > 0 ? 'checked' : ''}>
                        <div class="result-info">
                            <div class="result-title" title="${this.escapeHtml(item.title)}">${this.escapeHtml(item.title)}</div>
                            <div class="result-meta">
                                ${item.is_pack ? '<span class="badge badge-pack">PACK</span>' : ''}
                                <span id="fc-${idAttr}">${fcText} files</span>
                                <span>${this.formatSize(item.size)}</span>
                                <span>${Number(item.downloads || 0).toLocaleString()} DLs</span>
                                <span class="meta-creator">${this.escapeHtml(item.creator)}</span>
                            </div>
                        </div>
                        <a class="btn btn-sm btn-outline" href="${this.escapeHtml(item.archive_url)}" target="_blank" rel="noopener" data-external-link="true">IA &#8599;</a>
                        <button type="button" class="btn btn-sm btn-outline" data-action="open-modal" data-identifier="${idAttr}">Files</button>
                        <span class="expand-arrow" id="arrow-${idAttr}">&#9660;</span>
                    </div>
                    ${item.description ? `<div class="result-description">${this.escapeHtml(item.description)}</div>` : ''}
                    <div class="result-files" id="files-${idAttr}" style="display: none;"></div>
                </div>
            `;
        }).join('');

        this.renderPagination(data);
        this.updateDownloadButton();
    }

    renderPagination(data) {
        const pagination = document.getElementById('pagination');
        const { page, limit, total } = data;
        const totalPages = Math.min(200, Math.ceil(total / limit));
        if (totalPages <= 1) {
            pagination.innerHTML = '';
            return;
        }
        let html = `<button type="button" class="page-btn" data-page="${page - 1}" ${page <= 1 ? 'disabled' : ''}>&larr;</button>`;
        const startPage = Math.max(1, page - 2);
        const endPage = Math.min(totalPages, page + 2);
        if (startPage > 1) html += `<button type="button" class="page-btn" data-page="1">1</button>${startPage > 2 ? '<span class="page-ellipsis">…</span>' : ''}`;
        for (let i = startPage; i <= endPage; i++) {
            html += `<button type="button" class="page-btn ${i === page ? 'active' : ''}" data-page="${i}">${i}</button>`;
        }
        if (endPage < totalPages) html += `${endPage < totalPages - 1 ? '<span class="page-ellipsis">…</span>' : ''}<button type="button" class="page-btn" data-page="${totalPages}">${totalPages}</button>`;
        html += `<button type="button" class="page-btn" data-page="${page + 1}" ${page >= totalPages ? 'disabled' : ''}>&rarr;</button>`;
        pagination.innerHTML = html;
    }

    async loadItemFiles(identifier, { showAll = false, filter = '' } = {}) {
        const consoleVal = showAll ? 'all' : this.getActiveSearchConsole();
        const params = new URLSearchParams({ console: consoleVal, game_only: showAll ? 'false' : 'true', q: filter, limit: '500' });
        const response = await fetch(`/api/item/${encodeURIComponent(identifier)}/files?${params}`);
        const data = await this._parseJson(response);
        if (!response.ok) throw new Error(data.error || 'Failed to load files');

        const fcEl = document.getElementById(`fc-${identifier}`);
        if (fcEl && typeof data.total_item_files === 'number') fcEl.textContent = `${data.total_item_files.toLocaleString()} files`;

        this.loadedItemFiles.set(identifier, {
            title: data.title,
            restricted: Boolean(data.restricted),
            files: data.files || [],
            totalItemFiles: data.total_item_files,
            matchedCount: data.matched_count,
            truncated: data.truncated,
            showAll,
            filter
        });
        return this.loadedItemFiles.get(identifier);
    }

    async toggleItemExpand(identifier, forceOpen = false) {
        const filesDiv = document.getElementById(`files-${identifier}`);
        const arrow = document.getElementById(`arrow-${identifier}`);
        if (!filesDiv) return;

        const isVisible = filesDiv.style.display !== 'none';
        if (isVisible && !forceOpen) {
            filesDiv.style.display = 'none';
            if (arrow) arrow.innerHTML = '&#9660;';
            return;
        }

        filesDiv.style.display = 'block';
        if (arrow) arrow.innerHTML = '&#9650;';

        if (!this.loadedItemFiles.has(identifier)) {
            filesDiv.innerHTML = '<div class="loading-inline"><span class="spinner"></span> Loading files...</div>';
            try {
                const state = await this.loadItemFiles(identifier);
                if (state) this.renderItemFilesPanel(identifier);
            } catch (err) {
                filesDiv.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
            }
        } else {
            this.renderItemFilesPanel(identifier);
        }
    }

    _archiveCacheKey(identifier, archiveName) {
        return `${identifier}::${archiveName}`;
    }

    _splitArchivePath(filename) {
        const norm = String(filename || '').replace(/\\/g, '/').replace(/^\/+|\/+$/g, '');
        if (!norm.includes('/')) return { archive: '', inner: norm };
        const parts = norm.split('/');
        const exts = ['.tar.gz', '.tgz', '.zip', '.7z', '.rar', '.tar'];
        for (let i = 0; i < parts.length - 1; i++) {
            const low = parts[i].toLowerCase();
            if (exts.some(ext => low.endsWith(ext))) {
                return {
                    archive: parts.slice(0, i + 1).join('/'),
                    inner: parts.slice(i + 1).join('/'),
                };
            }
        }
        return { archive: '', inner: norm };
    }

    async loadArchiveContents(identifier, archiveName, opts = {}) {
        const key = this._archiveCacheKey(identifier, archiveName);
        const prev = this.loadedArchiveContents.get(key) || {};
        const showAll = opts.showAll !== undefined ? opts.showAll : Boolean(prev.showAll);
        const filter = opts.filter !== undefined ? opts.filter : (prev.filter || '');
        const consoleVal = this.getActiveSearchConsole();
        const params = new URLSearchParams({
            archive: archiveName,
            console: consoleVal,
            game_only: showAll ? 'false' : 'true',
            limit: '500',
        });
        if (filter) params.set('q', filter);

        const res = await fetch(`/api/item/${encodeURIComponent(identifier)}/archive-contents?${params.toString()}`);
        const data = await this._parseJson(res);
        if (!res.ok && res.status !== 403) {
            throw new Error(data.error || 'Failed to browse archive contents');
        }
        const nextState = {
            archive: archiveName,
            open: opts.open !== undefined ? opts.open : true,
            loading: false,
            supported: Boolean(data.supported),
            restricted: Boolean(data.restricted),
            error: data.error || '',
            files: data.files || [],
            totalEntries: data.total_entries || 0,
            matchedCount: data.matched_count || 0,
            truncated: Boolean(data.truncated),
            showAll,
            filter,
        };
        this.loadedArchiveContents.set(key, nextState);
        return nextState;
    }

    async toggleArchivePackBrowse(identifier, archiveName, context = 'inline') {
        const key = this._archiveCacheKey(identifier, archiveName);
        const existing = this.loadedArchiveContents.get(key);
        const rerender = () => {
            if (context === 'modal') this.renderModalFiles(identifier);
            else this.renderItemFilesPanel(identifier);
        };

        if (existing && !existing.loading) {
            existing.open = !existing.open;
            rerender();
            return;
        }

        this.loadedArchiveContents.set(key, {
            archive: archiveName,
            open: true,
            loading: true,
            supported: true,
            restricted: false,
            error: '',
            files: [],
            totalEntries: 0,
            matchedCount: 0,
            truncated: false,
            showAll: false,
            filter: '',
        });
        rerender();

        try {
            await this.loadArchiveContents(identifier, archiveName, { open: true, showAll: false, filter: '' });
        } catch (err) {
            this.loadedArchiveContents.set(key, {
                archive: archiveName,
                open: true,
                loading: false,
                supported: false,
                restricted: false,
                error: err.message,
                files: [],
                totalEntries: 0,
                matchedCount: 0,
                truncated: false,
                showAll: false,
                filter: '',
            });
        }
        rerender();
    }

    async reloadArchiveContents(identifier, archiveName, opts, context = 'inline') {
        const key = this._archiveCacheKey(identifier, archiveName);
        const rerender = () => {
            if (context === 'modal') this.renderModalFiles(identifier);
            else this.renderItemFilesPanel(identifier);
        };
        try {
            await this.loadArchiveContents(identifier, archiveName, { ...opts, open: true });
        } catch (err) {
            const st = this.loadedArchiveContents.get(key);
            if (st) {
                st.loading = false;
                st.supported = false;
                st.error = err.message;
            }
        }
        rerender();
    }

    _renderArchivePackDrawerHtml(identifier, archiveName, context = 'inline') {
        const key = this._archiveCacheKey(identifier, archiveName);
        const st = this.loadedArchiveContents.get(key);
        if (!st || !st.open) return '';

        const idAttr = this.escapeHtml(identifier);
        const archAttr = this.escapeHtml(archiveName);
        const ctxAttr = this.escapeHtml(context);
        const archBase = this.escapeHtml(archiveName.replace(/\\/g, '/').split('/').pop() || archiveName);

        if (st.loading) {
            return `
                <div class="archive-pack-drawer" data-pack-key="${this.escapeHtml(key)}">
                    <div class="loading-inline"><span class="spinner"></span> Opening ${archBase} on Internet Archive...</div>
                </div>
            `;
        }

        if (!st.supported) {
            return `
                <div class="archive-pack-drawer" data-pack-key="${this.escapeHtml(key)}">
                    <div class="pack-unsupported-note">${this.escapeHtml(st.error || 'Remote browsing is not available for this archive.')}</div>
                </div>
            `;
        }

        const innerListHtml = st.files.length === 0
            ? `<div class="empty-inline">No matching games inside ${archBase}. ${!st.showAll ? `<button type="button" class="btn btn-sm btn-outline" data-action="pack-show-all" data-identifier="${idAttr}" data-archive="${archAttr}" data-context="${ctxAttr}">Show All (${st.totalEntries})</button>` : ''}</div>`
            : st.files.map(inf => {
                const dlName = this.escapeHtml(inf.name);
                const innerLabel = this.escapeHtml(inf.inner_path || inf.display_name || inf.name);
                const det = this.detectConsole(inf.inner_path || inf.name);
                const sz = Number(inf.size) || 0;
                return `
                    <div class="file-item pack-member-item">
                        <input type="checkbox" class="file-checkbox pack-member-checkbox"
                               data-identifier="${idAttr}" data-filename="${dlName}" data-console="${this.escapeHtml(det)}"
                               data-size="${sz}" data-parent-archive="${archAttr}"
                               ${this.isFileSelected(identifier, inf.name) ? 'checked' : ''}>
                        <span class="file-name" title="${dlName}">${innerLabel}</span>
                        <span class="file-size">${this.formatSize(sz)}</span>
                        ${inf.extension ? `<span class="file-console">.${this.escapeHtml(inf.extension)}</span>` : ''}
                    </div>
                `;
            }).join('');

        return `
            <div class="archive-pack-drawer" data-pack-key="${this.escapeHtml(key)}">
                <div class="pack-drawer-toolbar">
                    <span class="files-summary">Inside <strong>${archBase}</strong> &middot; ${st.files.length}${st.truncated ? ` / ${st.matchedCount}` : ''} shown (${st.totalEntries} total)</span>
                    <div class="item-files-controls">
                        <input type="text" class="item-file-filter pack-file-filter"
                               placeholder="Filter games in pack..."
                               value="${this.escapeHtml(st.filter)}"
                               data-identifier="${idAttr}" data-archive="${archAttr}" data-context="${ctxAttr}">
                        <label class="check-label">
                            <input type="checkbox" class="pack-toggle-all"
                                   data-identifier="${idAttr}" data-archive="${archAttr}" data-context="${ctxAttr}"
                                   ${st.showAll ? 'checked' : ''}> All types
                        </label>
                        <button type="button" class="btn btn-sm btn-outline"
                                data-action="select-pack-files"
                                data-identifier="${idAttr}" data-archive="${archAttr}" data-context="${ctxAttr}">Select Shown</button>
                    </div>
                </div>
                <div class="pack-file-list">${innerListHtml}</div>
            </div>
        `;
    }

    _renderFileRowHtml(identifier, file, context = 'inline') {
        const idAttr = this.escapeHtml(identifier);
        const fn = this.escapeHtml(file.name);
        const detected = this.detectConsole(file.name);
        const sz = Number(file.size) || 0;
        const packState = file.browsable ? this.loadedArchiveContents.get(this._archiveCacheKey(identifier, file.name)) : null;
        const isPackOpen = Boolean(packState && packState.open);
        const browseBtn = file.browsable
            ? `<button type="button" class="btn-browse-pack ${isPackOpen ? 'is-open' : ''}" data-action="browse-archive" data-identifier="${idAttr}" data-archive="${fn}" data-context="${this.escapeHtml(context)}" title="Open this ROM pack to pick & download individual games inside">${isPackOpen ? 'Hide Pack' : 'Open Pack'}</button>`
            : '';
        const drawerHtml = file.browsable ? this._renderArchivePackDrawerHtml(identifier, file.name, context) : '';
        return `
            <div class="file-row-wrap">
                <div class="file-item">
                    <input type="checkbox" class="file-checkbox"
                           data-identifier="${idAttr}" data-filename="${fn}" data-console="${this.escapeHtml(detected)}" data-size="${sz}"
                           ${this.isFileSelected(identifier, file.name) ? 'checked' : ''}>
                    <span class="file-name" title="${fn}">${fn}</span>
                    ${browseBtn}
                    <span class="file-size">${this.formatSize(sz)}</span>
                    ${file.extension ? `<span class="file-console">.${this.escapeHtml(file.extension)}</span>` : ''}
                </div>
                ${drawerHtml}
            </div>
        `;
    }

    renderItemFilesPanel(identifier) {
        const filesDiv = document.getElementById(`files-${identifier}`);
        const state = this.loadedItemFiles.get(identifier);
        if (!filesDiv || !state) return;

        const idAttr = this.escapeHtml(identifier);
        const files = state.files;
        const restrictedBanner = state.restricted
            ? '<div class="restricted-notice">Login-restricted archive: requires Internet Archive sign-in.</div>'
            : '';

        const listHtml = files.length === 0
            ? `<div class="empty-inline">No matching files. ${!state.showAll ? `<button type="button" class="btn btn-sm btn-outline" data-action="show-all-files" data-identifier="${idAttr}">Show All (${state.totalItemFiles})</button>` : ''}</div>`
            : files.map(file => this._renderFileRowHtml(identifier, file, 'inline')).join('');

        filesDiv.innerHTML = `
            ${restrictedBanner}
            <div class="item-files-toolbar">
                <span class="files-summary">${files.length}${state.truncated ? ` / ${state.matchedCount}` : ''} shown (${state.totalItemFiles} total)</span>
                <div class="item-files-controls">
                    <input type="text" class="item-file-filter" placeholder="Filter files..." value="${this.escapeHtml(state.filter)}" data-identifier="${idAttr}">
                    <label class="check-label"><input type="checkbox" class="toggle-all-files" data-identifier="${idAttr}" ${state.showAll ? 'checked' : ''}> All types</label>
                    <button type="button" class="btn btn-sm btn-outline" data-action="select-item-files" data-identifier="${idAttr}">Select All</button>
                </div>
            </div>
            <div class="file-list">${listHtml}</div>
        `;
    }

    async handleResultsClick(e) {
        if (e.target.matches('input, label') || e.target.closest('[data-external-link]')) return;
        const actionEl = e.target.closest('[data-action]');
        if (!actionEl) return;
        const { action, identifier, archive, context } = actionEl.dataset;
        if (action === 'open-modal') {
            e.stopPropagation();
            this.openItemModal(identifier);
        } else if (action === 'toggle-expand') {
            this.toggleItemExpand(identifier);
        } else if (action === 'select-item-files') {
            e.stopPropagation();
            this.selectAllFilesInItem(identifier);
        } else if (action === 'show-all-files') {
            e.stopPropagation();
            await this.reloadItemFiles(identifier, { showAll: true });
        } else if (action === 'browse-archive') {
            e.stopPropagation();
            await this.toggleArchivePackBrowse(identifier, archive, context || 'inline');
        } else if (action === 'select-pack-files') {
            e.stopPropagation();
            this.selectAllFilesInArchive(identifier, archive, context || 'inline');
        } else if (action === 'pack-show-all') {
            e.stopPropagation();
            await this.reloadArchiveContents(identifier, archive, { showAll: true }, context || 'inline');
        }
    }

    async handleResultsChange(e) {
        const target = e.target;
        if (target.classList.contains('result-checkbox')) {
            const id = target.dataset.identifier;
            if (target.checked) {
                await this.toggleItemExpand(id, true);
                this.selectAllFilesInItem(id);
            } else {
                this.selectedItems.delete(id);
                document.getElementById(`files-${id}`)?.querySelectorAll('.file-checkbox').forEach(cb => { cb.checked = false; });
                this.updateDownloadButton();
                this.updateModalDownloadButton();
            }
        } else if (target.classList.contains('file-checkbox')) {
            this.toggleFile(
                target.dataset.identifier,
                target.dataset.filename,
                target.dataset.console,
                target.checked,
                target.dataset.size
            );
        } else if (target.classList.contains('toggle-all-files')) {
            const id = target.dataset.identifier;
            await this.reloadItemFiles(id, { showAll: target.checked, filter: this.loadedItemFiles.get(id)?.filter || '' });
        } else if (target.classList.contains('pack-toggle-all')) {
            const { identifier, archive, context } = target.dataset;
            await this.reloadArchiveContents(identifier, archive, { showAll: target.checked }, context || 'inline');
        }
    }

    handleResultsInput(e) {
        if (e.target.classList.contains('pack-file-filter')) {
            const { identifier, archive, context } = e.target.dataset;
            const filterText = e.target.value;
            const key = this._archiveCacheKey(identifier, archive);
            clearTimeout(this._archiveFilterTimers[key]);
            this._archiveFilterTimers[key] = setTimeout(async () => {
                await this.reloadArchiveContents(identifier, archive, { filter: filterText }, context || 'inline');
                const root = context === 'modal' ? document.getElementById('modalBody') : document.getElementById(`files-${identifier}`);
                const inp = root?.querySelector(`.archive-pack-drawer[data-pack-key="${CSS.escape(key)}"] .pack-file-filter`);
                if (inp) { inp.focus(); inp.setSelectionRange(inp.value.length, inp.value.length); }
            }, 250);
            return;
        }
        if (!e.target.classList.contains('item-file-filter')) return;
        const id = e.target.dataset.identifier;
        const filterText = e.target.value;
        clearTimeout(this._filterTimers[id]);
        this._filterTimers[id] = setTimeout(async () => {
            await this.reloadItemFiles(id, { showAll: this.loadedItemFiles.get(id)?.showAll || false, filter: filterText });
            const inp = document.getElementById(`files-${id}`)?.querySelector('.item-file-filter:not(.pack-file-filter)');
            if (inp) { inp.focus(); inp.setSelectionRange(inp.value.length, inp.value.length); }
        }, 300);
    }

    async reloadItemFiles(id, opts) {
        try {
            await this.loadItemFiles(id, opts);
            this.renderItemFilesPanel(id);
        } catch (err) {
            const div = document.getElementById(`files-${id}`);
            if (div) div.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
        }
    }

    findResultCheckbox(id) {
        for (const el of document.querySelectorAll('.result-item')) {
            if (el.dataset.identifier === id) return el.querySelector('.result-checkbox');
        }
        return null;
    }

    toggleFile(id, filename, consoleKey, checked, size = 0) {
        if (!this.selectedItems.has(id)) this.selectedItems.set(id, new Map());
        const map = this.selectedItems.get(id);
        const searchConsole = this.getActiveSearchConsole();
        const effectiveConsole = searchConsole !== 'all' ? searchConsole : (consoleKey || this.detectConsole(filename));
        if (checked) {
            // If selecting an individual game inside a pack, uncheck the outer archive so we don't download both
            const split = this._splitArchivePath(filename);
            if (split.archive && map.has(split.archive)) {
                map.delete(split.archive);
                document.querySelectorAll('.file-checkbox').forEach(cb => {
                    if (cb.dataset.identifier === id && cb.dataset.filename === split.archive) cb.checked = false;
                });
            }
            map.set(filename, { console: effectiveConsole, searchConsole, size: Number(size) || 0 });
        } else {
            map.delete(filename);
            if (map.size === 0) this.selectedItems.delete(id);
        }
        const parentCb = this.findResultCheckbox(id);
        if (parentCb) parentCb.checked = this.selectedItems.has(id);
        document.querySelectorAll('.file-checkbox').forEach(cb => {
            if (cb.dataset.identifier === id && cb.dataset.filename === filename) cb.checked = checked;
        });
        this.updateDownloadButton();
        this.updateModalDownloadButton();
    }

    isFileSelected(id, filename) {
        return this.selectedItems.has(id) && this.selectedItems.get(id).has(filename);
    }

    selectAllFilesInItem(id) {
        const container = document.getElementById(`files-${id}`);
        const cbs = container ? container.querySelectorAll('.file-checkbox:not(.pack-member-checkbox)') : [];
        const searchConsole = this.getActiveSearchConsole();
        if (!this.selectedItems.has(id)) this.selectedItems.set(id, new Map());
        const map = this.selectedItems.get(id);
        cbs.forEach(cb => {
            cb.checked = true;
            const effectiveConsole = searchConsole !== 'all' ? searchConsole : (cb.dataset.console || this.detectConsole(cb.dataset.filename));
            map.set(cb.dataset.filename, { console: effectiveConsole, searchConsole, size: Number(cb.dataset.size) || 0 });
        });
        if (map.size === 0) this.selectedItems.delete(id);
        const parentCb = this.findResultCheckbox(id);
        if (parentCb) parentCb.checked = map.size > 0;
        this.updateDownloadButton();
        this.updateModalDownloadButton();
    }

    selectAllFilesInArchive(identifier, archiveName, context = 'inline') {
        const key = this._archiveCacheKey(identifier, archiveName);
        const root = context === 'modal' ? document.getElementById('modalBody') : document.getElementById(`files-${identifier}`);
        const drawer = root?.querySelector(`.archive-pack-drawer[data-pack-key="${CSS.escape(key)}"]`);
        const cbs = drawer ? drawer.querySelectorAll('.pack-member-checkbox') : [];
        if (cbs.length === 0) return;

        const searchConsole = this.getActiveSearchConsole();
        if (!this.selectedItems.has(identifier)) this.selectedItems.set(identifier, new Map());
        const map = this.selectedItems.get(identifier);
        if (map.has(archiveName)) {
            map.delete(archiveName);
            document.querySelectorAll('.file-checkbox').forEach(cb => {
                if (cb.dataset.identifier === identifier && cb.dataset.filename === archiveName) cb.checked = false;
            });
        }
        cbs.forEach(cb => {
            cb.checked = true;
            const effectiveConsole = searchConsole !== 'all' ? searchConsole : (cb.dataset.console || this.detectConsole(cb.dataset.filename));
            map.set(cb.dataset.filename, { console: effectiveConsole, searchConsole, size: Number(cb.dataset.size) || 0 });
            document.querySelectorAll('.file-checkbox').forEach(other => {
                if (other.dataset.identifier === identifier && other.dataset.filename === cb.dataset.filename) other.checked = true;
            });
        });
        const parentCb = this.findResultCheckbox(identifier);
        if (parentCb) parentCb.checked = map.size > 0;
        this.updateDownloadButton();
        this.updateModalDownloadButton();
    }

    selectAllLoaded() {
        const cbs = document.querySelectorAll('#resultsContainer .file-checkbox:not(.pack-member-checkbox)');
        if (cbs.length === 0) {
            this.showNoticePopup('No Files Loaded', ['Expand a result first to load its files.']);
            return;
        }
        const searchConsole = this.getActiveSearchConsole();
        cbs.forEach(cb => {
            cb.checked = true;
            const id = cb.dataset.identifier;
            if (!this.selectedItems.has(id)) this.selectedItems.set(id, new Map());
            const effectiveConsole = searchConsole !== 'all' ? searchConsole : (cb.dataset.console || this.detectConsole(cb.dataset.filename));
            this.selectedItems.get(id).set(cb.dataset.filename, { console: effectiveConsole, searchConsole, size: Number(cb.dataset.size) || 0 });
        });
        document.querySelectorAll('.result-item').forEach(el => {
            const cb = el.querySelector('.result-checkbox');
            if (cb) cb.checked = this.selectedItems.has(el.dataset.identifier);
        });
        this.updateDownloadButton();
    }

    deselectAll() {
        this.selectedItems.clear();
        document.querySelectorAll('.file-checkbox, .result-checkbox').forEach(cb => { cb.checked = false; });
        this.updateDownloadButton();
        this.updateModalDownloadButton();
    }

    updateDownloadButton() {
        const dock = document.getElementById('floatingDownloadDock');
        const btn = document.getElementById('downloadBtn');
        const countEl = document.getElementById('floatingDownloadCount');
        const clearEl = document.getElementById('floatingClearBtn');
        let total = 0;
        this.selectedItems.forEach(m => { total += m.size; });
        if (dock) dock.classList.toggle('is-empty', total === 0);
        if (btn) btn.disabled = total === 0;
        if (countEl) {
            countEl.textContent = total > 99 ? '99+' : String(total);
            countEl.style.display = total > 0 ? 'inline-flex' : 'none';
        }
        if (clearEl) clearEl.style.display = total > 0 ? 'inline-block' : 'none';
    }

    /** Infer console from active dropdown or an unambiguous single-console extension (archives/shared -> 'unspecified'). */
    detectConsole(filename) {
        const activeConsole = this.getActiveSearchConsole();
        if (activeConsole && activeConsole !== 'all') return activeConsole;
        if (!filename || !filename.includes('.')) return 'unspecified';
        const lower = filename.toLowerCase();
        if (lower.endsWith('.iso.gz')) return 'xbox360';
        if (!this._uniqueExtMap) {
            const counts = {};
            const owners = {};
            const archiveExts = new Set(['.zip', '.7z', '.rar', '.gz', '.tar.gz', '.tgz']);
            for (const [ckey, cfg] of Object.entries(this.consoleConfig || {})) {
                for (const ext of (cfg.readable_extensions || cfg.extensions || [])) {
                    const e = ext.toLowerCase();
                    if (archiveExts.has(e)) continue;
                    counts[e] = (counts[e] || 0) + 1;
                    owners[e] = ckey;
                }
            }
            this._uniqueExtMap = {};
            for (const [e, cnt] of Object.entries(counts)) {
                if (cnt === 1) this._uniqueExtMap[e] = owners[e];
            }
        }
        const ext = '.' + lower.split('.').pop();
        return this._uniqueExtMap[ext] || 'unspecified';
    }

    // ---- Item Files Modal ----

    async openItemModal(identifier) {
        this.currentModalIdentifier = identifier;
        document.getElementById('modalTitle').textContent = 'Loading...';
        document.getElementById('modalBody').innerHTML = '<div class="loading-box"><span class="spinner"></span></div>';
        this.openModal('itemModal');
        try {
            const state = await this.loadItemFiles(identifier, { showAll: this.loadedItemFiles.get(identifier)?.showAll || false, filter: '' });
            if (!state) return;
            document.getElementById('modalTitle').textContent = state.title;
            this.renderModalFiles(identifier);
        } catch (err) {
            document.getElementById('modalBody').innerHTML = `<div class="error-box">${this.escapeHtml(err.message)}</div>`;
        }
    }

    renderModalFiles(identifier) {
        const state = this.loadedItemFiles.get(identifier);
        if (!state) return;
        const idAttr = this.escapeHtml(identifier);
        const filesHtml = state.files.length === 0
            ? '<div class="empty-inline">No matching files.</div>'
            : state.files.map(file => this._renderFileRowHtml(identifier, file, 'modal')).join('');

        document.getElementById('modalBody').innerHTML = `
            ${state.restricted ? '<div class="restricted-notice">Login-restricted archive: requires Internet Archive sign-in.</div>' : ''}
            <div class="item-files-toolbar" style="margin-bottom: 10px;">
                <input type="text" class="item-file-filter modal-file-filter" placeholder="Filter filenames..." value="${this.escapeHtml(state.filter)}" data-identifier="${idAttr}">
                <div class="item-files-controls">
                    <label class="check-label"><input type="checkbox" class="modal-toggle-all" data-identifier="${idAttr}" ${state.showAll ? 'checked' : ''}> All types</label>
                    <button type="button" class="btn btn-sm btn-outline" data-action="modal-select-all" data-identifier="${idAttr}">Select Visible</button>
                </div>
            </div>
            <div class="file-list">${filesHtml}</div>
        `;
        this.updateModalDownloadButton();
    }

    async handleModalChange(e) {
        if (e.target.classList.contains('file-checkbox')) {
            this.toggleFile(
                e.target.dataset.identifier,
                e.target.dataset.filename,
                e.target.dataset.console,
                e.target.checked,
                e.target.dataset.size
            );
        } else if (e.target.classList.contains('modal-toggle-all')) {
            const id = e.target.dataset.identifier;
            await this.loadItemFiles(id, { showAll: e.target.checked, filter: this.loadedItemFiles.get(id)?.filter || '' });
            this.renderModalFiles(id);
        } else if (e.target.classList.contains('pack-toggle-all')) {
            const { identifier, archive } = e.target.dataset;
            await this.reloadArchiveContents(identifier, archive, { showAll: e.target.checked }, 'modal');
        }
    }

    handleModalInput(e) {
        if (e.target.classList.contains('pack-file-filter')) {
            const { identifier, archive } = e.target.dataset;
            const filterText = e.target.value;
            const key = this._archiveCacheKey(identifier, archive);
            clearTimeout(this._archiveFilterTimers[key]);
            this._archiveFilterTimers[key] = setTimeout(async () => {
                await this.reloadArchiveContents(identifier, archive, { filter: filterText }, 'modal');
                const inp = document.querySelector(`#modalBody .archive-pack-drawer[data-pack-key="${CSS.escape(key)}"] .pack-file-filter`);
                if (inp) { inp.focus(); inp.setSelectionRange(inp.value.length, inp.value.length); }
            }, 250);
            return;
        }
        if (!e.target.classList.contains('modal-file-filter')) return;
        const id = e.target.dataset.identifier;
        const filterText = e.target.value;
        clearTimeout(this._modalFilterTimer);
        this._modalFilterTimer = setTimeout(async () => {
            await this.loadItemFiles(id, { showAll: this.loadedItemFiles.get(id)?.showAll || false, filter: filterText });
            this.renderModalFiles(id);
            const inp = document.querySelector('#modalBody .modal-file-filter');
            if (inp) { inp.focus(); inp.setSelectionRange(inp.value.length, inp.value.length); }
        }, 300);
    }

    async handleModalClick(e) {
        if (e.target.matches('input, label')) return;
        const actionEl = e.target.closest('[data-action]');
        if (!actionEl) return;
        const { action, identifier, archive } = actionEl.dataset;
        if (action === 'browse-archive') {
            e.stopPropagation();
            await this.toggleArchivePackBrowse(identifier, archive, 'modal');
            return;
        }
        if (action === 'select-pack-files') {
            e.stopPropagation();
            this.selectAllFilesInArchive(identifier, archive, 'modal');
            return;
        }
        if (action === 'pack-show-all') {
            e.stopPropagation();
            await this.reloadArchiveContents(identifier, archive, { showAll: true }, 'modal');
            return;
        }
        if (action !== 'modal-select-all') return;
        const id = identifier;
        const searchConsole = this.getActiveSearchConsole();
        if (!this.selectedItems.has(id)) this.selectedItems.set(id, new Map());
        const map = this.selectedItems.get(id);
        document.querySelectorAll('#modalBody .file-checkbox:not(.pack-member-checkbox)').forEach(cb => {
            cb.checked = true;
            const effectiveConsole = searchConsole !== 'all' ? searchConsole : (cb.dataset.console || this.detectConsole(cb.dataset.filename));
            map.set(cb.dataset.filename, { console: effectiveConsole, searchConsole, size: Number(cb.dataset.size) || 0 });
        });
        const parentCb = this.findResultCheckbox(id);
        if (parentCb) parentCb.checked = map.size > 0;
        this.updateDownloadButton();
        this.updateModalDownloadButton();
    }

    updateModalDownloadButton() {
        if (!this.currentModalIdentifier) return;
        const count = this.selectedItems.get(this.currentModalIdentifier)?.size || 0;
        const btn = document.getElementById('modalDownloadBtn');
        btn.disabled = count === 0;
        btn.textContent = count > 0 ? `Download (${count})` : 'Download';
    }

    // ---- Downloads ----

    _collectSelectedDownloads() {
        const list = [];
        this.selectedItems.forEach((map, identifier) => {
            const itemTitle = this.loadedItemFiles.get(identifier)?.title || this.searchResultTitles.get(identifier) || '';
            map.forEach((meta, filename) => {
                list.push({
                    identifier,
                    filename,
                    item_title: itemTitle,
                    size: meta.size || 0,
                    console: meta.console,
                    search_console: meta.searchConsole,
                });
            });
        });
        return list;
    }

    /** Open the destination modal so the user can choose Auto-Sort, Downloads, or a specific console before downloading. */
    openDownloadConfirmModal(overrideList = null, fromItemModal = false) {
        const list = overrideList || this._collectSelectedDownloads();
        if (list.length === 0) return;
        this.pendingDownloadList = list;
        this.pendingDownloadFromModal = fromItemModal;

        const activeSearch = this.getActiveSearchConsole();
        const autoSortDefault = document.getElementById('discoverAutoSortToggle')?.checked !== false;
        const selectEl = document.getElementById('dlTargetSelect');
        if (selectEl) {
            if (activeSearch && activeSearch !== 'all' && this.consoleConfig[activeSearch]) {
                selectEl.value = activeSearch;
            } else {
                selectEl.value = autoSortDefault ? 'auto' : 'downloads';
            }
        }

        document.getElementById('dlConfirmCount').textContent = String(list.length);
        const listEl = document.getElementById('dlConfirmFileList');
        listEl.innerHTML = list.slice(0, 60).map(item => {
            const split = this._splitArchivePath(item.filename);
            const bn = item.filename.replace(/\\/g, '/').split('/').pop() || item.filename;
            const packTag = split.archive
                ? `<span class="pack-source-tag" title="Extracted from ${this.escapeHtml(split.archive)}">from ${this.escapeHtml(split.archive.split('/').pop())}</span>`
                : '';
            const hint = this.detectConsole(item.filename);
            const hintLabel = (hint && hint !== 'unspecified' && this.consoleConfig[hint])
                ? this.consoleConfig[hint].name
                : 'Auto / Inspect';
            return `
                <div class="file-item">
                    <span class="file-name" title="${this.escapeHtml(item.filename)}">${this.escapeHtml(bn)}</span>
                    ${packTag}
                    <span class="file-console">${this.escapeHtml(hintLabel)}</span>
                </div>
            `;
        }).join('') + (list.length > 60 ? `<div class="empty-inline">...and ${list.length - 60} more file(s)</div>` : '');

        this.updateDownloadConfirmHint();
        this.openModal('downloadConfirmModal');
    }

    updateDownloadConfirmHint() {
        const val = document.getElementById('dlTargetSelect')?.value || 'auto';
        const hintEl = document.getElementById('dlTargetHint');
        const previewEl = document.getElementById('dlConfirmDestPreview');
        const dlDir = this.downloadFolders['all'] || 'Downloads';

        if (val === 'auto') {
            if (hintEl) hintEl.textContent = 'Downloads to host staging first, inspects headers, nested folders & zips, then routes & converts to the detected console.';
            if (previewEl) previewEl.textContent = `Smart Auto-Sort (fallback → ${dlDir})`;
        } else if (val === 'downloads') {
            if (hintEl) hintEl.textContent = 'Saves straight to your Downloads folder without console sorting (archives >4GB auto-extract for FAT32).';
            if (previewEl) previewEl.textContent = dlDir;
        } else if (val === 'xbox360') {
            const p = this.downloadFolders['xbox360'] || 'Games Xbox360';
            if (hintEl) hintEl.textContent = 'Converts Xbox 360 ISOs/archives into FAT32-safe GOD packages automatically.';
            if (previewEl) previewEl.textContent = p;
        } else if (val === 'xbox_og') {
            const p = this.downloadFolders['xbox_og'] || 'Games Xbox';
            if (hintEl) hintEl.textContent = 'Extracts Original Xbox ISOs/archives into playable default.xbe game folders.';
            if (previewEl) previewEl.textContent = p;
        } else {
            const cfg = this.consoleConfig[val];
            const custom = this.downloadFolders[val];
            const romsRoot = this.downloadFolders['roms_root'];
            const sub = cfg?.folder || val;
            const resolved = custom || (romsRoot ? `${romsRoot}/${sub}` : `Apps/Salvia/roms/${sub}`);
            if (hintEl) hintEl.textContent = `Unpacks nested folders/zips if needed and validates readable ${cfg?.name || val} files.`;
            if (previewEl) previewEl.textContent = resolved;
        }
    }

    async confirmStartDownload() {
        if (!this.pendingDownloadList || this.pendingDownloadList.length === 0) return;
        const targetMode = document.getElementById('dlTargetSelect')?.value || 'auto';
        const list = this.pendingDownloadList.map(item => ({
            ...item,
            target_mode: targetMode,
            console: (targetMode !== 'auto' && targetMode !== 'downloads') ? targetMode : item.console,
            search_console: (targetMode === 'auto' || targetMode === 'downloads') ? 'all' : targetMode,
        }));
        const fromModal = this.pendingDownloadFromModal;
        const clearModalId = this._pendingModalClearId;
        this.pendingDownloadList = null;
        this.pendingDownloadFromModal = false;
        this._pendingModalClearId = null;
        this.closeModal('downloadConfirmModal');
        if (fromModal && clearModalId) {
            this.selectedItems.delete(clearModalId);
            this.updateSelectionBar();
        } else if (!fromModal) {
            this.deselectAll();
        }
        await this.startDownload(list);
    }

    async startDownload(overrideList = null) {
        if (this._startingDownload) return;
        const downloads = overrideList || this._collectSelectedDownloads();
        if (downloads.length === 0) return;

        this._startingDownload = true;
        if (this.activeView !== 'discover' && this.activeView !== 'queue') {
            this.switchView('discover');
        }

        const sec = document.getElementById('downloadSection');
        if (sec) sec.style.display = 'block';
        document.getElementById('downloadStatus').textContent = `Adding ${downloads.length} file(s) to queue...`;
        document.getElementById('downloadErrors').style.display = 'none';
        document.getElementById('errorList').innerHTML = '';

        try {
            const autoSortAll = document.getElementById('discoverAutoSortToggle')?.checked !== false;
            const res = await fetch('/api/download', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ downloads, auto_sort_all: autoSortAll })
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Download failed to queue');
            if (!overrideList) {
                this.deselectAll();
            }
            this.currentDownloadTask = data.task_id;
            await this.loadQueue();
            this.startQueuePoll();
        } catch (err) {
            document.getElementById('downloadStatus').textContent = `Error: ${err.message}`;
            document.getElementById('closeDownloadBtn').style.display = 'inline-flex';
        } finally {
            this._startingDownload = false;
        }
    }

    async startModalDownload() {
        if (!this.currentModalIdentifier) return;
        const map = this.selectedItems.get(this.currentModalIdentifier);
        if (!map || map.size === 0) return;
        const modalId = this.currentModalIdentifier;
        const itemTitle = this.loadedItemFiles.get(modalId)?.title || this.searchResultTitles.get(modalId) || '';
        const list = [];
        map.forEach((meta, filename) => {
            list.push({
                identifier: modalId,
                filename,
                item_title: itemTitle,
                console: meta.console,
                search_console: meta.searchConsole,
                size: meta.size || 0,
            });
        });
        this._pendingModalClearId = modalId;
        this.closeModal('itemModal');
        this.openDownloadConfirmModal(list, true);
    }

    async cancelCurrentDownload() {
        if (!this.currentDownloadTask) return;
        const btn = document.getElementById('cancelDownloadBtn');
        if (btn) {
            btn.disabled = true;
            btn.textContent = 'Stopping...';
        }
        try {
            const res = await fetch(`/api/download-cancel/${encodeURIComponent(this.currentDownloadTask)}`, { method: 'POST' });
            if (!res.ok) throw new Error(`HTTP ${res.status}`);
            await this.loadQueue();
        } catch (err) {
            console.error('Cancel download error:', err);
        } finally {
            if (btn) {
                btn.disabled = false;
                btn.textContent = 'Cancel';
            }
        }
    }

    /** Attach the live Discover progress strip & Queue poller to a task_id (e.g. started by the AI Assistant). */
    attachToDownloadTask(taskId) {
        if (!taskId) return;
        this.currentDownloadTask = taskId;
        const sec = document.getElementById('downloadSection');
        if (sec) sec.style.display = 'block';
        document.getElementById('downloadStatus').textContent = 'Added to download queue...';
        this.loadQueue();
        this.startQueuePoll();
    }

    // ============ FULL DOWNLOAD QUEUE (PAUSE / RESUME / REMOVE / RETRY) ============

    startQueuePoll() {
        if (this.queuePollTimer) return;
        this.queuePollTimer = setInterval(() => this.loadQueue(), 1000);
    }

    stopQueuePoll() {
        if (this.queuePollTimer) {
            clearInterval(this.queuePollTimer);
            this.queuePollTimer = null;
        }
    }

    async loadQueue() {
        try {
            const res = await fetch('/api/queue');
            if (!res.ok) return;
            const data = await this._parseJson(res);
            this._applyQueueSnapshot(data);
        } catch (err) {
            console.error('Queue poll error:', err);
        }
    }

    _applyQueueSnapshot(data) {
        const prevItems = this.queueItems || [];
        const prevStatuses = new Map(prevItems.map(it => [it.id, it.status]));

        this.queueItems = data.items || [];
        this.queuePaused = Boolean(data.paused);
        const counts = data.counts || { active: 0, queued: 0, paused: 0, completed: 0, error: 0, cancelled: 0, total: 0 };
        const inProgressCount = (counts.active || 0) + (counts.queued || 0);
        const pendingOrPaused = inProgressCount + (counts.paused || 0);

        // Update nav badge & clickable header queue pill
        const badge = document.getElementById('queueCountBadge');
        if (badge) {
            badge.textContent = pendingOrPaused > 99 ? '99+' : String(pendingOrPaused);
            badge.style.display = pendingOrPaused > 0 ? 'inline-flex' : 'none';
            badge.classList.toggle('paused', this.queuePaused && counts.active === 0);
        }
        const hdrChip = document.getElementById('headerQueueChip');
        if (hdrChip) {
            if (pendingOrPaused > 0) {
                hdrChip.style.display = 'inline-flex';
                hdrChip.classList.toggle('paused', this.queuePaused && counts.active === 0);
                hdrChip.textContent = (this.queuePaused && counts.active === 0)
                    ? `Queue: Paused (${pendingOrPaused})`
                    : `Queue: ${pendingOrPaused} left`;
            } else {
                hdrChip.style.display = 'none';
            }
        }

        // Update Discover's compact progress card
        this._updateDiscoverProgressStrip(counts);

        // Update Queue tab view
        this.renderQueue();

        // Detect newly completed/errored items to refresh Library/History and surface extraction warnings
        let anyNewlyFinished = false;
        const newNotices = [];
        for (const it of this.queueItems) {
            const prevSt = prevStatuses.get(it.id);
            const isFinished = ['completed', 'error', 'cancelled'].includes(it.status);
            if (isFinished && prevSt && !['completed', 'error', 'cancelled'].includes(prevSt)) {
                anyNewlyFinished = true;
                if (!this._notifiedQueueIds.has(it.id)) {
                    this._notifiedQueueIds.add(it.id);
                    if (it.converted_god && it.converted_god.length > 0) {
                        newNotices.push(`Converted to Xbox 360 GOD: ${it.converted_god.join(', ')}`);
                    }
                    if (it.warnings && it.warnings.length > 0) {
                        newNotices.push(...it.warnings);
                    }
                }
            }
        }
        if (anyNewlyFinished) {
            this.scheduleLibraryRefresh(inProgressCount === 0);
            if (inProgressCount === 0 || (Date.now() - (this._lastHistoryAutoRefresh || 0)) > 3500) {
                this._lastHistoryAutoRefresh = Date.now();
                this.loadDownloadHistory(true);
            }
        }
        if (newNotices.length > 0) {
            this.showNoticePopup('Extraction & Validation Notice', newNotices);
        }

        // Keep polling while anything is actively running or queued (stop when completely idle/paused)
        if (inProgressCount > 0) {
            this.startQueuePoll();
        } else {
            this.stopQueuePoll();
        }
    }

    _updateDiscoverProgressStrip(counts) {
        const sec = document.getElementById('downloadSection');
        if (!sec || sec.style.display === 'none') return;

        const items = this.queueItems || [];
        if (items.length === 0) {
            sec.style.display = 'none';
            return;
        }

        const total = items.length;
        const done = (counts.completed || 0) + (counts.error || 0) + (counts.cancelled || 0);
        const active = items.find(it => it.status === 'downloading' || it.status === 'processing');
        const pendingOrPaused = (counts.active || 0) + (counts.queued || 0) + (counts.paused || 0);

        let eff = done;
        if (active && active.bytes_total > 0) {
            eff += Math.min(0.99, active.bytes_done / active.bytes_total);
        }
        const pct = total > 0 ? Math.min(100, (eff / total) * 100) : 0;
        document.getElementById('progressFill').style.width = `${pct.toFixed(1)}%`;
        document.getElementById('progressText').textContent = `${done} / ${total}`;

        const pauseBtn = document.getElementById('discoverPauseQueueBtn');
        const cancelBtn = document.getElementById('cancelDownloadBtn');
        const closeBtn = document.getElementById('closeDownloadBtn');

        if (pendingOrPaused > 0) {
            if (pauseBtn) {
                pauseBtn.style.display = 'inline-flex';
                pauseBtn.textContent = this.queuePaused ? 'Resume' : 'Pause';
            }
            if (cancelBtn) {
                cancelBtn.style.display = this.currentDownloadTask ? 'inline-flex' : 'none';
                cancelBtn.disabled = false;
                cancelBtn.textContent = 'Cancel';
            }
            if (closeBtn) closeBtn.style.display = 'inline-flex';
            document.getElementById('downloadStatus').textContent = this.queuePaused && !active
                ? `Queue paused (${pendingOrPaused} remaining)`
                : `Processing queue (${Math.min(total, done + 1)} of ${total})...`;
        } else {
            if (pauseBtn) pauseBtn.style.display = 'none';
            if (cancelBtn) cancelBtn.style.display = 'none';
            if (closeBtn) closeBtn.style.display = 'inline-flex';
            const errCount = counts.error || 0;
            const okCount = counts.completed || 0;
            document.getElementById('downloadStatus').textContent = errCount > 0
                ? `Finished: ${okCount} installed, ${errCount} error(s).`
                : `Finished! ${okCount} item(s) installed.`;
        }

        const cfEl = document.getElementById('downloadCurrentFile');
        if (active) {
            const bytes = active.bytes_total > 0
                ? ` (${this.formatSize(active.bytes_done)} / ${this.formatSize(active.bytes_total)})`
                : (active.bytes_done > 0 ? ` (${this.formatSize(active.bytes_done)})` : '');
            cfEl.textContent = `${active.stage || 'Downloading'}: ${active.display_name}${bytes}`;
        } else {
            cfEl.textContent = '';
        }

        const errs = items.filter(it => it.status === 'error' && it.error);
        if (errs.length > 0) {
            document.getElementById('downloadErrors').style.display = 'block';
            document.getElementById('errorList').innerHTML = errs.slice(0, 6).map(e =>
                `<li><strong>${this.escapeHtml(e.display_name)}</strong>: ${this.escapeHtml(e.error)}</li>`
            ).join('');
        } else {
            document.getElementById('downloadErrors').style.display = 'none';
        }
    }

    renderQueue() {
        const listEl = document.getElementById('queueList');
        if (!listEl) return;

        const items = this.queueItems || [];
        const q = (document.getElementById('queueFilterInput')?.value || '').trim().toLowerCase();
        const stFilter = this.queueFilterStatus || 'all';

        const activeCnt = items.filter(i => i.status === 'downloading' || i.status === 'processing').length;
        const queuedCnt = items.filter(i => i.status === 'queued').length;
        const pausedCnt = items.filter(i => i.status === 'paused').length;
        const doneCnt = items.filter(i => i.status === 'completed').length;
        const errCnt = items.filter(i => i.status === 'error').length;
        const finishedCnt = doneCnt + errCnt + items.filter(i => i.status === 'cancelled').length;
        const hasPending = (activeCnt + queuedCnt + pausedCnt) > 0;

        const sumEl = document.getElementById('queueSummaryText');
        if (sumEl) {
            sumEl.textContent = items.length === 0
                ? 'No downloads queued'
                : `${activeCnt} active · ${queuedCnt} queued · ${pausedCnt} paused · ${doneCnt} completed${errCnt > 0 ? ` · ${errCnt} failed` : ''}${this.queuePaused ? ' (Queue Paused)' : ''}`;
        }

        const prBtn = document.getElementById('queuePauseResumeBtn');
        if (prBtn) {
            prBtn.disabled = !hasPending;
            prBtn.textContent = this.queuePaused ? 'Resume Queue' : 'Pause Queue';
        }
        const cfBtn = document.getElementById('queueClearFinishedBtn');
        if (cfBtn) cfBtn.disabled = finishedCnt === 0;
        const caBtn = document.getElementById('queueClearAllBtn');
        if (caBtn) caBtn.disabled = items.length === 0;

        const filtered = items.filter(it => {
            if (stFilter === 'active' && !['downloading', 'processing', 'queued'].includes(it.status)) return false;
            if (stFilter === 'paused' && it.status !== 'paused') return false;
            if (stFilter === 'completed' && it.status !== 'completed') return false;
            if (stFilter === 'error' && !['error', 'cancelled'].includes(it.status)) return false;
            if (!q) return true;
            return [it.display_name, it.filename, it.console_name, it.identifier, it.destination]
                .join(' ').toLowerCase().includes(q);
        });

        if (filtered.length === 0) {
            listEl.innerHTML = `<div class="empty-box"><p>${items.length === 0 ? 'Your download queue is empty. Select files in Discover or ask the AI to add games.' : 'No queue items match your filter.'}</p></div>`;
            return;
        }

        const statusLabels = {
            downloading: 'Downloading',
            processing: 'Processing',
            queued: 'Queued',
            paused: 'Paused',
            completed: 'Done',
            error: 'Error',
            cancelled: 'Cancelled',
        };

        listEl.innerHTML = filtered.map(it => {
            const isActive = it.status === 'downloading' || it.status === 'processing';
            const isPaused = it.status === 'paused';
            const showBar = isActive || (isPaused && it.bytes_done > 0);
            const pct = it.bytes_total > 0 ? Math.min(100, (it.bytes_done / it.bytes_total) * 100) : (isActive ? 15 : 0);
            const byteStr = it.bytes_total > 0
                ? `${this.formatSize(it.bytes_done)} / ${this.formatSize(it.bytes_total)}`
                : (it.bytes_done > 0 ? this.formatSize(it.bytes_done) : '');

            const actionBtns = [];
            if (it.status === 'queued' || it.status === 'downloading') {
                actionBtns.push(`<button type="button" class="btn btn-sm btn-outline" data-q-act="pause" data-qid="${this.escapeHtml(it.id)}">Pause</button>`);
            } else if (it.status === 'paused') {
                actionBtns.push(`<button type="button" class="btn btn-sm btn-primary" data-q-act="resume" data-qid="${this.escapeHtml(it.id)}">Resume</button>`);
            } else if (it.status === 'error' || it.status === 'cancelled') {
                actionBtns.push(`<button type="button" class="btn btn-sm btn-outline" data-q-act="retry" data-qid="${this.escapeHtml(it.id)}">Retry</button>`);
            } else if (it.status === 'completed' && it.addon_offer) {
                actionBtns.push(`<button type="button" class="btn btn-sm btn-primary" data-q-act="addons" data-qid="${this.escapeHtml(it.id)}" title="Find Title Updates, Compatibility Packs & DLCs for the full experience">Get TUs / DLC / Compat</button>`);
            }
            actionBtns.push(`<button type="button" class="btn btn-sm btn-outline" data-q-act="remove" data-qid="${this.escapeHtml(it.id)}" title="Remove from queue">&times;</button>`);

            return `
                <div class="queue-item-card ${isActive ? 'is-active' : ''} ${isPaused ? 'is-paused' : ''}">
                    <div class="queue-item-main">
                        <div class="list-row-top">
                            <span class="status-pill status-${this.escapeHtml(it.status)}">${this.escapeHtml(statusLabels[it.status] || it.status)}</span>
                            <span class="history-filename" title="${this.escapeHtml(it.filename)}">${this.escapeHtml(it.display_name)}</span>
                            ${it.archive_source ? `<span class="pack-source-tag" title="Extracted from ${this.escapeHtml(it.archive_source)}">from ${this.escapeHtml(it.archive_source)}</span>` : ''}
                            <span class="file-console">${this.escapeHtml(it.console_name || 'Auto')}</span>
                        </div>
                        ${showBar ? `
                            <div class="queue-progress-wrap">
                                <div class="queue-progress-bar">
                                    <div class="queue-progress-fill ${isPaused ? 'paused' : ''}" style="width: ${pct.toFixed(1)}%;"></div>
                                </div>
                                <span class="queue-stage-text">${this.escapeHtml(it.stage || '')}${byteStr ? ` · ${byteStr}` : ''}</span>
                            </div>
                        ` : ''}
                        ${it.note ? `<div class="history-meta"><span class="success-text">${this.escapeHtml(it.note)}</span></div>` : ''}
                        ${it.destination ? `<div class="comp-path" title="${this.escapeHtml(it.destination)}">${this.escapeHtml(it.destination)}</div>` : ''}
                        ${it.error ? `<div class="error-text">${this.escapeHtml(it.error)}</div>` : ''}
                    </div>
                    <div class="btn-row">
                        ${actionBtns.join('')}
                    </div>
                </div>
            `;
        }).join('');
    }

    async handleQueueClick(e) {
        const btn = e.target.closest('[data-q-act]');
        if (!btn) return;
        const { qAct: act, qid } = btn.dataset;
        btn.disabled = true;
        try {
            if (act === 'pause') await this.pauseQueueItem(qid);
            else if (act === 'resume') await this.resumeQueueItem(qid);
            else if (act === 'retry') await this.retryQueueItem(qid);
            else if (act === 'remove') await this.removeQueueItem(qid);
            else if (act === 'addons') {
                const it = (this.queueItems || []).find(x => x.id === qid);
                if (it && it.addon_offer) {
                    await this.openXbox360AddonsModal(
                        it.addon_offer.title_name || it.display_name,
                        it.addon_offer.title_id || '',
                        it.addon_offer.media_id || ''
                    );
                }
            }
        } finally {
            btn.disabled = false;
        }
    }

    async openXbox360AddonsModal(titleName, titleId = '', mediaId = '') {
        const modal = document.getElementById('xbox360AddonsModal');
        const titleEl = document.getElementById('addonsModalTitle');
        const subEl = document.getElementById('addonsModalSubtitle');
        const bodyEl = document.getElementById('addonsModalBody');
        const stEl = document.getElementById('addonsModalStatus');
        if (!modal || !bodyEl) return;

        titleEl.textContent = `Full Experience Add-ons: ${titleName}`;
        subEl.textContent = titleId
            ? `Title ID ${titleId} · Checking XboxUnity Title Updates, Compatibility Packs & DLCs`
            : 'Checking XboxUnity Title Updates, Compatibility Packs & DLCs';
        bodyEl.innerHTML = '<div class="loading-box"><span class="spinner"></span><p>Searching XboxUnity &amp; Internet Archive for Title Updates, Compatibility Packs &amp; DLCs...</p></div>';
        stEl.textContent = 'Loading...';
        this.openModal('xbox360AddonsModal');

        try {
            const res = await fetch('/api/xbox360/addons-for-game', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ title_name: titleName, title_id: titleId, media_id: mediaId }),
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Failed to look up add-ons');

            const tus = data.title_updates || [];
            const compats = data.compat_packs || [];
            const dlcs = data.dlcs || [];
            const iaTus = data.ia_title_updates || [];

            const renderIaList = (items, emptyMsg, modeKey) => {
                if (!items.length) return `<p class="hint-line">${this.escapeHtml(emptyMsg)}</p>`;
                return items.slice(0, 6).map(it => `
                    <div class="list-row" style="padding: 8px 0; border-bottom: 1px solid var(--border); display: flex; justify-content: space-between; align-items: center; gap: 10px;">
                        <div style="min-width: 0;">
                            <div style="font-weight: 600;">${this.escapeHtml(it.title || it.identifier)}</div>
                            <div class="hint-line">${this.escapeHtml(it.identifier)}${it.size ? ' · ' + this.formatSize(it.size) : ''}</div>
                        </div>
                        <button type="button" class="btn btn-sm btn-outline addon-open-discover-btn"
                                data-query="${this.escapeHtml(it.title || titleName)}"
                                data-mode="${this.escapeHtml(modeKey)}">Inspect in Discover</button>
                    </div>
                `).join('');
            };

            const tuHtml = tus.length
                ? tus.slice(0, 6).map(tu => `
                    <div class="list-row" style="padding: 8px 0; border-bottom: 1px solid var(--border); display: flex; justify-content: space-between; align-items: center; gap: 10px;">
                        <div>
                            <div style="font-weight: 600;">${this.escapeHtml(tu.display_name)}${tu.media_id_match ? ' <span class="badge badge-accent">Exact Media ID</span>' : ''}</div>
                            <div class="hint-line">v${this.escapeHtml(tu.version || '?')} · ${this.escapeHtml(tu.filename)}${tu.size ? ' · ' + this.formatSize(tu.size) : ''}</div>
                        </div>
                        <button type="button" class="btn btn-sm btn-primary addon-install-tu-btn"
                                data-tid="${this.escapeHtml(tu.title_id)}"
                                data-tuid="${this.escapeHtml(tu.tuid)}"
                                data-fn="${this.escapeHtml(tu.filename)}"
                                data-url="${this.escapeHtml(tu.download_url)}">Install TU</button>
                    </div>
                `).join('')
                : renderIaList(iaTus, 'No XboxUnity Title Updates found for this Title ID (or Title ID not detected yet).', 'tu');

            bodyEl.innerHTML = `
                <div class="sub-card" style="margin-bottom: 12px;">
                    <h4>Title Updates (XboxUnity &amp; Internet Archive)</h4>
                    ${tuHtml}
                </div>
                <div class="sub-card" style="margin-bottom: 12px;">
                    <h4>Compatibility Packs &amp; HD Content Packs</h4>
                    ${renderIaList(compats, 'No separate Compatibility Packs found for this title.', 'compat')}
                </div>
                <div class="sub-card">
                    <h4>DLCs, Map Packs &amp; Expansions</h4>
                    ${renderIaList(dlcs, 'No DLC packs found on Internet Archive for this title.', 'dlc')}
                </div>
            `;

            bodyEl.querySelectorAll('.addon-install-tu-btn').forEach(b => {
                b.addEventListener('click', async () => {
                    b.disabled = true;
                    b.textContent = 'Installing...';
                    stEl.textContent = `Installing ${b.dataset.fn}...`;
                    try {
                        const r = await fetch('/api/xbox360/install-unity-tu', {
                            method: 'POST',
                            headers: { 'Content-Type': 'application/json' },
                            body: JSON.stringify({
                                title_id: b.dataset.tid,
                                tuid: b.dataset.tuid,
                                filename: b.dataset.fn,
                                download_url: b.dataset.url,
                            }),
                        });
                        const out = await this._parseJson(r);
                        if (!r.ok || !out.ok) throw new Error(out.error || 'TU install failed');
                        b.textContent = 'Installed';
                        stEl.textContent = `Installed Title Update -> ${out.destination}`;
                    } catch (err) {
                        b.disabled = false;
                        b.textContent = 'Retry Install';
                        stEl.textContent = `Error: ${err.message}`;
                    }
                });
            });

            bodyEl.querySelectorAll('.addon-open-discover-btn').forEach(b => {
                b.addEventListener('click', () => {
                    this.closeModal('xbox360AddonsModal');
                    this.switchView('discover');
                    this.searchType = b.dataset.mode || 'dlc';
                    document.querySelectorAll('.search-mode-tabs .mode-btn').forEach(m => {
                        m.classList.toggle('active', m.dataset.mode === this.searchType);
                    });
                    const cf = document.getElementById('consoleFilter');
                    if (cf) cf.value = 'xbox360';
                    const si = document.getElementById('searchInput');
                    if (si) si.value = b.dataset.query || titleName;
                    this.performSearch(1);
                });
            });

            stEl.textContent = `Found ${tus.length + iaTus.length} TU(s), ${compats.length} Compatibility Pack(s), ${dlcs.length} DLC result(s).`;
        } catch (err) {
            bodyEl.innerHTML = `<div class="error-text">${this.escapeHtml(err.message)}</div>`;
            stEl.textContent = 'Lookup failed';
        }
    }

    async toggleGlobalQueuePause() {
        const endpoint = this.queuePaused ? '/api/queue/resume' : '/api/queue/pause';
        const res = await fetch(endpoint, { method: 'POST' });
        if (res.ok) this._applyQueueSnapshot(await this._parseJson(res));
    }

    async pauseQueueItem(itemId) {
        const res = await fetch(`/api/queue/${encodeURIComponent(itemId)}/pause`, { method: 'POST' });
        if (res.ok) this._applyQueueSnapshot(await this._parseJson(res));
    }

    async resumeQueueItem(itemId) {
        const res = await fetch(`/api/queue/${encodeURIComponent(itemId)}/resume`, { method: 'POST' });
        if (res.ok) this._applyQueueSnapshot(await this._parseJson(res));
    }

    async retryQueueItem(itemId) {
        const res = await fetch(`/api/queue/${encodeURIComponent(itemId)}/retry`, { method: 'POST' });
        if (res.ok) this._applyQueueSnapshot(await this._parseJson(res));
    }

    async removeQueueItem(itemId) {
        const res = await fetch(`/api/queue/${encodeURIComponent(itemId)}`, { method: 'DELETE' });
        if (res.ok) this._applyQueueSnapshot(await this._parseJson(res));
    }

    async clearFinishedQueue() {
        const res = await fetch('/api/queue/clear-finished', { method: 'POST' });
        if (res.ok) this._applyQueueSnapshot(await this._parseJson(res));
    }

    async clearAllQueue() {
        if (!confirm('Cancel active downloads and clear the entire queue?')) return;
        const res = await fetch('/api/queue/clear-all', { method: 'POST' });
        if (res.ok) this._applyQueueSnapshot(await this._parseJson(res));
    }

    // ============ UNIFIED LIBRARY VIEWER (WITH ALL RELATED ASSETS) ============

    stopAssetPoll() {
        if (this._assetPollTimer) {
            clearInterval(this._assetPollTimer);
            this._assetPollTimer = null;
        }
    }

    async reloadLibraryCovers() {
        const btn = document.getElementById('reloadCoversBtn');
        if (btn) { btn.disabled = true; btn.textContent = 'Reloading...'; }
        try {
            this.stopAssetPoll();
            this._hydratedAssetKeys.clear();
            this._prefetchedAssetKeys.clear();
            await fetch('/api/library/refresh-assets', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ clear_files: true })
            });
            this.libraryItems.forEach(it => { it.has_cached_cover = false; });
            this.assetCacheBust = Date.now();
            this.renderLibrary();
        } catch (err) {
            console.error('Failed to reload covers:', err);
        } finally {
            if (btn) { btn.disabled = false; btn.textContent = 'Reload Covers'; }
        }
    }

    /** Coalesce/throttle rapid library refreshes during mass downloads so the UI & USB drive never stall. */
    scheduleLibraryRefresh(immediate = false) {
        if (immediate) {
            clearTimeout(this._libraryThrottleTimer);
            this._libraryThrottleTimer = null;
            this._lastLibraryAutoRefresh = Date.now();
            this.loadLibrary(false, true);
            return;
        }
        const elapsed = Date.now() - this._lastLibraryAutoRefresh;
        if (elapsed >= 3500 && !this._libraryLoadInFlight) {
            this._lastLibraryAutoRefresh = Date.now();
            this.loadLibrary(false, true);
            return;
        }
        if (this._libraryThrottleTimer) return;
        const delay = Math.max(400, 3500 - elapsed);
        this._libraryThrottleTimer = setTimeout(() => {
            this._libraryThrottleTimer = null;
            this._lastLibraryAutoRefresh = Date.now();
            this.loadLibrary(false, true);
        }, delay);
    }

    updateScanStatusChip(scanning, stage = '', foundCount = 0) {
        const chip = document.getElementById('libScanStatusChip');
        if (!chip) return;
        if (scanning) {
            const label = stage || 'Scanning library...';
            chip.textContent = foundCount > 0 ? `${label} (${foundCount})` : label;
            chip.style.display = 'inline-flex';
        } else {
            chip.textContent = '';
            chip.style.display = 'none';
        }
    }

    startLibraryScanPoll() {
        if (this._libraryScanPollTimer) return;
        this._libraryScanPollTimer = setInterval(async () => {
            try {
                const res = await fetch('/api/library/status');
                if (!res.ok) { this.stopLibraryScanPoll(); return; }
                const st = await this._parseJson(res);
                this.updateScanStatusChip(Boolean(st.scanning), st.stage, st.found_count || 0);
                // Stream newly found games live into the Library while the scan is still running!
                if ((st.scan_version || 0) !== this._libraryScanVersion) {
                    this.loadLibrary(false, false);
                } else if (st.scanning && this.libraryItems.length === 0 && this.activeView === 'library') {
                    const grid = document.getElementById('libraryGrid');
                    const p = grid?.querySelector('.loading-box p');
                    if (p) {
                        const cnt = st.found_count > 0 ? ` (${st.found_count.toLocaleString()} found so far)` : '';
                        p.textContent = `${st.stage || 'Scanning library...'}${cnt}`;
                    }
                }
                if (!st.scanning) {
                    this.stopLibraryScanPoll();
                    this.loadLibrary(false, false);
                }
            } catch (_) {
                this.stopLibraryScanPoll();
            }
        }, 550);
    }

    stopLibraryScanPoll() {
        if (this._libraryScanPollTimer) {
            clearInterval(this._libraryScanPollTimer);
            this._libraryScanPollTimer = null;
        }
        this.updateScanStatusChip(false);
    }

    _rebuildLibraryIndex() {
        this._libraryByAssetKey.clear();
        for (const it of this.libraryItems) {
            if (it && it.asset_key) {
                const list = this._libraryByAssetKey.get(it.asset_key);
                if (list) list.push(it);
                else this._libraryByAssetKey.set(it.asset_key, [it]);
            }
        }
    }

    async loadLibrary(retryMissedCovers = false, forceRefresh = false) {
        if (this._libraryLoadInFlight) {
            this._libraryLoadQueued = true;
            this._libraryLoadQueuedForce = this._libraryLoadQueuedForce || Boolean(forceRefresh || retryMissedCovers);
            return;
        }
        this._libraryLoadInFlight = true;
        const grid = document.getElementById('libraryGrid');
        const refreshBtn = document.getElementById('refreshLibraryBtn');
        const wantForce = Boolean(forceRefresh || retryMissedCovers);

        // Only show full-grid spinner when we have zero items yet; otherwise keep existing cards interactive!
        if (this.activeView === 'library' && this.libraryItems.length === 0) {
            grid.innerHTML = '<div class="loading-box" style="grid-column: 1 / -1;"><span class="spinner"></span><p>Scanning library...</p></div>';
        } else if (wantForce) {
            this.updateScanStatusChip(true, 'Refreshing library...');
        }
        if (refreshBtn && wantForce) {
            refreshBtn.disabled = true;
        }

        try {
            if (retryMissedCovers) {
                this._hydratedAssetKeys.clear();
                this._prefetchedAssetKeys.clear();
                await fetch('/api/library/refresh-assets', {
                    method: 'POST',
                    headers: { 'Content-Type': 'application/json' },
                    body: JSON.stringify({ clear_files: false })
                });
                this.assetCacheBust = Date.now();
            }

            const url = wantForce ? '/api/library?refresh=1' : '/api/library';
            const res = await fetch(url);
            if (!res.ok) return;
            const data = await this._parseJson(res);

            const nextVersion = data.scan_version || 0;
            const versionChanged = nextVersion !== this._libraryScanVersion || this.libraryItems.length !== (data.items || []).length;
            this._libraryScanVersion = nextVersion;

            if (versionChanged || this.libraryItems.length === 0 || retryMissedCovers) {
                this.libraryItems = data.items || [];
                this._rebuildLibraryIndex();
            }

            const badge = document.getElementById('libraryCountBadge');
            badge.textContent = String(this.libraryItems.length);
            badge.style.display = this.libraryItems.length > 0 ? 'inline-flex' : 'none';

            const t = data.target || {};
            const summary = document.getElementById('libTargetSummary');
            const spaceEl = document.getElementById('libSpaceChip');
            if (t.connected) {
                const msNote = data.scan_elapsed_ms > 0 ? ` • ${this.libraryItems.length.toLocaleString()} titles` : '';
                summary.textContent = `Target: ${t.path || 'Local'}${msNote}`;
                spaceEl.textContent = t.space && t.space.total > 0 ? `${this.formatSize(t.space.free)} free` : '';
                spaceEl.style.display = spaceEl.textContent ? 'inline-flex' : 'none';
            } else if (t.error) {
                summary.textContent = `Target notice: ${t.error}`;
                spaceEl.style.display = 'none';
            }

            if (data.scanning) {
                this.updateScanStatusChip(true, data.scan_stage || 'Scanning library...', data.scan_found || 0);
                this.startLibraryScanPoll();
            } else {
                this.stopLibraryScanPoll();
            }

            if (this.activeView === 'library' || this.libraryItems.length === 0) {
                if (data.scanning && this.libraryItems.length === 0) {
                    const cntNote = (data.scan_found || 0) > 0 ? ` (${Number(data.scan_found).toLocaleString()} found so far)` : '';
                    grid.innerHTML = `<div class="loading-box" style="grid-column: 1 / -1;"><span class="spinner"></span><p>${this.escapeHtml((data.scan_stage || 'Scanning library in background...') + cntNote)}</p></div>`;
                } else {
                    this.renderLibrary();
                }
            }
        } catch (err) {
            if (this.activeView === 'library' && this.libraryItems.length === 0) {
                grid.innerHTML = `<div class="error-box" style="grid-column: 1 / -1;">${this.escapeHtml(err.message)}</div>`;
            }
        } finally {
            this._libraryLoadInFlight = false;
            if (refreshBtn) refreshBtn.disabled = false;
            if (this._libraryLoadQueued) {
                const nextForce = this._libraryLoadQueuedForce;
                this._libraryLoadQueued = false;
                this._libraryLoadQueuedForce = false;
                this.loadLibrary(false, nextForce);
            }
        }
    }

    /** Enqueue missing boxart covers in one non-blocking batch (deduplicated, visible items prioritized first). */
    async prefetchMissingCovers(itemsList) {
        const missing = [];
        for (const it of (itemsList || [])) {
            if (it.has_cached_cover) continue;
            const k = `${it.console_key}:${it.asset_key}:boxart`;
            if (this._prefetchedAssetKeys.has(k)) continue;
            this._prefetchedAssetKeys.add(k);
            missing.push({
                console_key: it.console_key,
                asset_key: it.asset_key,
                asset_type: 'boxart',
                title: it.title,
                ext: (it.formats && it.formats[0]) || '',
            });
            if (missing.length >= 200) break;
        }
        if (missing.length === 0) {
            return;
        }
        try {
            const res = await fetch('/api/library/assets/prefetch', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ items: missing })
            });
            if (!res.ok) return;
            const st = await this._parseJson(res);
            this._applyAssetStatus(st);
            if (st.pending > 0) this.startAssetPoll();
        } catch (err) {
            console.debug('Asset prefetch notice:', err);
        }
    }

    startAssetPoll() {
        if (this._assetPollTimer) return;
        this._assetPollTimer = setInterval(async () => {
            if (this.activeView !== 'library' && !document.getElementById('libraryItemModal')?.classList.contains('active')) {
                this.stopAssetPoll();
                return;
            }
            try {
                const res = await fetch('/api/library/assets/status');
                if (!res.ok) { this.stopAssetPoll(); return; }
                const st = await this._parseJson(res);
                this._applyAssetStatus(st);
                if (st.pending <= 0) {
                    this.stopAssetPoll();
                }
            } catch (err) {
                this.stopAssetPoll();
            }
        }, 1200);
    }

    updateCoverStatusChip(completed, total) {
        const chip = document.getElementById('libCoverStatusChip');
        if (!chip) return;
        if (total > 0 && completed < total) {
            chip.textContent = `Covers: ${completed}/${total}`;
            chip.style.display = 'inline-flex';
        } else {
            chip.textContent = '';
            chip.style.display = 'none';
        }
    }

    _applyAssetStatus(st) {
        this.updateCoverStatusChip(st.completed || 0, st.pending > 0 ? (st.total || 0) : 0);
        const ready = st.ready || {};
        for (const [readyKey, ts] of Object.entries(ready)) {
            if (this._hydratedAssetKeys.has(readyKey)) continue;
            this._hydratedAssetKeys.add(readyKey);
            const parts = readyKey.split(':');
            if (parts.length < 3) continue;
            const assetType = parts.pop();
            const assetKey = parts.pop();

            if (assetType === 'boxart') {
                const matched = this._libraryByAssetKey.get(assetKey);
                if (matched) {
                    for (const item of matched) item.has_cached_cover = true;
                }
                document.querySelectorAll(`img[data-asset-key="${CSS.escape(assetKey)}"][data-asset-type="boxart"]`).forEach(img => {
                    const base = img.dataset.assetBaseUrl;
                    if (base) img.src = `${base}&v=${ts}`;
                });
            } else if (assetType === 'title' || assetType === 'snap') {
                const wrap = document.getElementById(assetType === 'title' ? 'assetTitleWrap' : 'assetSnapWrap');
                const img = wrap?.querySelector('img');
                if (img && img.dataset.assetKey === assetKey && img.dataset.assetBaseUrl) {
                    wrap.style.display = '';
                    img.src = `${img.dataset.assetBaseUrl}&v=${ts}`;
                }
            }
        }
    }

    _buildInlineCoverPlaceholder(item) {
        const label = (item.console_name || 'GAME').toUpperCase().slice(0, 16).replace(/[<>&"']/g, '');
        const sub = (item.title || item.asset_key || '').replace(/[^0-9A-Za-z ._-]/g, '').slice(0, 22);
        const accent = (item.console_key === 'xbox360' || item.console_key === 'xbox_og') ? '%23238636' : '%231f6feb';
        return (
            `data:image/svg+xml;utf8,` +
            `<svg xmlns='http://www.w3.org/2000/svg' width='220' height='300' viewBox='0 0 220 300'>` +
            `<rect width='220' height='300' rx='10' fill='%23161b22'/>` +
            `<rect x='8' y='8' width='204' height='284' rx='6' fill='none' stroke='%2330363d' stroke-width='2'/>` +
            `<rect x='8' y='8' width='204' height='32' rx='6' fill='${accent}'/>` +
            `<text x='110' y='29' fill='%23ffffff' font-family='sans-serif' font-size='12' font-weight='bold' text-anchor='middle'>${encodeURIComponent(label)}</text>` +
            `<text x='110' y='155' fill='%23c9d1d9' font-family='sans-serif' font-size='12' text-anchor='middle'>${encodeURIComponent(sub)}</text>` +
            `<text x='110' y='180' fill='%236e7681' font-family='sans-serif' font-size='10' text-anchor='middle'>Loading Cover...</text>` +
            `</svg>`
        );
    }

    _buildLibraryCardHtml(item) {
        const extParam = item.formats && item.formats[0] ? `&ext=${encodeURIComponent(item.formats[0])}` : '';
        const baseBoxartUrl = `/api/library/asset/${encodeURIComponent(item.console_key)}/${encodeURIComponent(item.asset_key)}/boxart?title=${encodeURIComponent(item.title)}${extParam}&enqueue=0`;
        const bustParam = this.assetCacheBust ? `&v=${this.assetCacheBust}` : '';
        // Only issue an HTTP image request when cover is already cached; pending covers use a zero-latency inline SVG!
        const imgSrc = item.has_cached_cover ? `${baseBoxartUrl}${bustParam}` : this._buildInlineCoverPlaceholder(item);
        const badges = (item.formats || []).slice(0, 2).map(f => `<span class="badge badge-accent">${this.escapeHtml(f)}</span>`).join('');
        return `
            <div class="lib-card ${item.dlc_only_warning ? 'lib-card-warn' : ''}" data-item-id="${this.escapeHtml(item.id)}">
                <div class="lib-cover-wrap">
                    <img src="${imgSrc}"
                         data-asset-key="${this.escapeHtml(item.asset_key)}"
                         data-asset-type="boxart"
                         data-asset-base-url="${this.escapeHtml(baseBoxartUrl)}"
                         alt="${this.escapeHtml(item.title)}" loading="lazy" decoding="async">
                    <span class="lib-console-tag">${this.escapeHtml(item.console_name)}</span>
                    ${item.dlc_only_warning ? '<span class="badge badge-pack lib-warn-tag">DLC ONLY</span>' : ''}
                </div>
                <div class="lib-info">
                    <div class="lib-title" title="${this.escapeHtml(item.title)}">${this.escapeHtml(item.title)}</div>
                    <div class="lib-sub">
                        <span>${item.title_id ? this.escapeHtml(item.title_id) : this.formatSize(item.total_size)}</span>
                        ${item.title_id && item.total_size > 0 ? `<span>${this.formatSize(item.total_size)}</span>` : ''}
                    </div>
                    <div class="lib-badges">
                        ${badges}
                        ${(item.dlcs || []).length > 0 ? `<span class="badge badge-guest">${item.dlcs.length} DLC</span>` : ''}
                        ${(item.tus || []).length > 0 ? `<span class="badge badge-guest">${item.tus.length} TU</span>` : ''}
                    </div>
                </div>
            </div>
        `;
    }

    _disconnectLibraryObserver() {
        if (this._libraryObserver) {
            this._libraryObserver.disconnect();
            this._libraryObserver = null;
        }
    }

    _appendNextLibraryChunk() {
        const grid = document.getElementById('libraryGrid');
        if (!grid) return;
        const total = this._libraryFiltered.length;
        if (this._libraryRenderedCount >= total) return;

        const oldSentinel = document.getElementById('libraryLoadMoreWrap');
        if (oldSentinel) oldSentinel.remove();

        const start = this._libraryRenderedCount;
        const end = Math.min(total, start + this._libraryChunkSize);
        const slice = this._libraryFiltered.slice(start, end);

        const fragHtml = slice.map(it => this._buildLibraryCardHtml(it)).join('');
        grid.insertAdjacentHTML('beforeend', fragHtml);
        this._libraryRenderedCount = end;

        if (this.activeView === 'library') {
            this.prefetchMissingCovers(slice);
        }

        if (this._libraryRenderedCount < total) {
            const remaining = total - this._libraryRenderedCount;
            grid.insertAdjacentHTML(
                'beforeend',
                `<div id="libraryLoadMoreWrap" class="lib-load-more-wrap">` +
                `<span>Showing ${this._libraryRenderedCount.toLocaleString()} of ${total.toLocaleString()} titles</span>` +
                `<button type="button" id="libraryLoadMoreBtn" class="btn btn-sm btn-outline">Load ${Math.min(this._libraryChunkSize, remaining)} More</button>` +
                `</div>`
            );
            const sentinel = document.getElementById('libraryLoadMoreWrap');
            if (sentinel && typeof IntersectionObserver !== 'undefined') {
                this._disconnectLibraryObserver();
                this._libraryObserver = new IntersectionObserver((entries) => {
                    if (entries.some(e => e.isIntersecting)) {
                        this._appendNextLibraryChunk();
                    }
                }, { rootMargin: '420px' });
                this._libraryObserver.observe(sentinel);
            }
        } else {
            this._disconnectLibraryObserver();
        }
    }

    renderLibrary() {
        const grid = document.getElementById('libraryGrid');
        if (!grid) return;
        const q = (document.getElementById('libSearchInput')?.value || '').trim().toLowerCase();
        const cat = document.getElementById('libCategoryFilter')?.value || 'all';

        const filtered = this.libraryItems.filter(item => {
            if (cat.startsWith('console:')) {
                if (item.console_key !== cat.slice(8)) return false;
            } else if (cat !== 'all') {
                if (item.platform !== cat) return false;
            }
            if (!q) return true;
            return (
                item.title.toLowerCase().includes(q) ||
                (item.title_id || '').toLowerCase().includes(q) ||
                (item.console_name || '').toLowerCase().includes(q)
            );
        });

        this._disconnectLibraryObserver();
        this._libraryFiltered = filtered;
        this._libraryRenderedCount = 0;

        if (filtered.length === 0) {
            grid.innerHTML = `<div class="empty-box" style="grid-column: 1 / -1;"><p>${this.libraryItems.length === 0 ? 'Your library is empty. Download games in Discover or import local files.' : 'No installed games match your filter.'}</p></div>`;
            return;
        }

        grid.innerHTML = '';
        this._appendNextLibraryChunk();
    }

    openLibraryItemModal(itemId) {
        const item = this.libraryItems.find(x => x.id === itemId);
        if (!item) return;
        this.selectedLibraryItem = item;

        document.getElementById('libModalTitle').textContent = item.title_id ? `${item.title} [${item.title_id}]` : item.title;

        const baseAsset = `/api/library/asset/${encodeURIComponent(item.console_key)}/${encodeURIComponent(item.asset_key)}`;
        const extParam = item.formats && item.formats[0] ? `&ext=${encodeURIComponent(item.formats[0])}` : '';
        const bustParam = this.assetCacheBust ? `&v=${this.assetCacheBust}` : '';
        const qBase = `?title=${encodeURIComponent(item.title)}${extParam}&enqueue=0`;
        const boxartBase = `${baseAsset}/boxart${qBase}`;
        const titleBase = `${baseAsset}/title${qBase}`;
        const snapBase = `${baseAsset}/snap${qBase}`;
        const iconUrl = item.has_stfs_icon ? `${baseAsset}/icon` : '';

        const renderGroup = (label, list) => {
            if (!list || list.length === 0) return '';
            return `
                <div class="detail-section">
                    <h4>${label} (${list.length})</h4>
                    <div class="file-list">
                        ${list.map(c => `
                            <div class="file-item">
                                <div class="file-name" title="${this.escapeHtml(c.rel_path || c.full_path)}">
                                    <strong>${this.escapeHtml(c.name)}</strong>
                                    <div class="comp-path">${this.escapeHtml(c.rel_path || c.full_path || '')}</div>
                                </div>
                                <span class="file-console">${this.escapeHtml(c.type_label || '')}</span>
                                ${c.size > 0 ? `<span class="file-size">${this.formatSize(c.size)}</span>` : ''}
                                <button type="button" class="btn btn-sm btn-danger"
                                        data-lib-del="${this.escapeHtml(item.source === 'target' ? (c.rel_path || c.full_path) : (c.full_path || c.rel_path))}"
                                        data-lib-del-data="${this.escapeHtml(item.source === 'target' ? (c.data_rel_path || '') : (c.data_full_path || c.data_rel_path || ''))}"
                                        data-lib-del-label="${this.escapeHtml(c.name)}">Delete</button>
                            </div>
                        `).join('')}
                    </div>
                </div>
            `;
        };

        document.getElementById('libModalBody').innerHTML = `
            <div class="detail-hero">
                <img src="${boxartBase}${bustParam}"
                     data-asset-key="${this.escapeHtml(item.asset_key)}"
                     data-asset-type="boxart"
                     data-asset-base-url="${this.escapeHtml(boxartBase)}"
                     alt="Boxart" class="detail-cover">
                <div class="detail-meta">
                    <div class="detail-title-row">
                        ${iconUrl ? `<img src="${iconUrl}" alt="Icon" class="detail-stfs-icon" onerror="this.style.display='none'">` : ''}
                        <h3>${this.escapeHtml(item.title)}</h3>
                    </div>
                    <div class="detail-kv">
                        <span><strong>System:</strong> ${this.escapeHtml(item.console_name)}</span>
                        ${item.title_id ? `<span><strong>Title ID:</strong> <code>${this.escapeHtml(item.title_id)}</code></span>` : ''}
                        <span><strong>Format:</strong> ${this.escapeHtml((item.formats || []).join(', ') || 'Content')}</span>
                        ${item.total_size > 0 ? `<span><strong>Size:</strong> ${this.formatSize(item.total_size)}</span>` : ''}
                    </div>
                    ${item.dlc_only_warning ? '<div class="restricted-notice" style="margin-top: 8px;">DLC / Title Update only — install the base game GOD disc to launch in Aurora.</div>' : ''}
                    ${item.console_key === 'xbox360' ? '<div style="margin-top: 10px;"><button type="button" class="btn btn-sm btn-primary" data-lib-addons="1">Find Title Updates, Compatibility Packs &amp; DLCs</button></div>' : ''}

                    <div class="assets-strip">
                        <div class="asset-thumb" id="assetTitleWrap">
                            <img src="${titleBase}${bustParam}"
                                 data-asset-key="${this.escapeHtml(item.asset_key)}"
                                 data-asset-type="title"
                                 data-asset-base-url="${this.escapeHtml(titleBase)}"
                                 alt="Title Screen" onload="this.parentElement.classList.add('loaded')" onerror="this.parentElement.style.display='none'">
                            <span>Title Screen</span>
                        </div>
                        <div class="asset-thumb" id="assetSnapWrap">
                            <img src="${snapBase}${bustParam}"
                                 data-asset-key="${this.escapeHtml(item.asset_key)}"
                                 data-asset-type="snap"
                                 data-asset-base-url="${this.escapeHtml(snapBase)}"
                                 alt="Screenshot" onload="this.parentElement.classList.add('loaded')" onerror="this.parentElement.style.display='none'">
                            <span>Gameplay</span>
                        </div>
                    </div>
                </div>
            </div>
            ${renderGroup('Base Game / ROM', item.discs)}
            ${renderGroup('Xbox Live Arcade', item.xblas)}
            ${renderGroup('DLC / Add-ons', item.dlcs)}
            ${renderGroup('Title Updates', item.tus)}
            ${renderGroup('Other', item.other_items)}
        `;
        this.openModal('libraryItemModal');

        // Background-fetch boxart + title screen + gameplay snap for this game without blocking UI
        const extVal = (item.formats && item.formats[0]) || '';
        fetch('/api/library/assets/prefetch', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({
                items: ['boxart', 'title', 'snap'].map(asset_type => ({
                    console_key: item.console_key,
                    asset_key: item.asset_key,
                    asset_type,
                    title: item.title,
                    ext: extVal,
                }))
            })
        }).then(r => r.ok ? r.json() : null).then(st => {
            if (st) {
                this._applyAssetStatus(st);
                if (st.pending > 0) this.startAssetPoll();
            }
        }).catch(() => {});
    }

    async deleteLibraryPaths(source, paths, label) {
        if (!confirm(`Delete "${label}" permanently?`)) return;
        try {
            const res = await fetch('/api/library/delete', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ source, paths })
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Delete failed');
            await this.loadLibrary();
            const stillThere = this.libraryItems.find(x => x.id === this.selectedLibraryItem?.id);
            if (stillThere) this.openLibraryItemModal(stillThere.id);
            else this.closeModal('libraryItemModal');
        } catch (err) {
            this.showNoticePopup('Delete Error', [err.message]);
        }
    }

    async deleteSelectedLibraryItem() {
        const item = this.selectedLibraryItem;
        if (!item) return;
        const paths = [];
        const isTarget = item.source === 'target';
        [...(item.discs || []), ...(item.xblas || []), ...(item.dlcs || []), ...(item.tus || []), ...(item.other_items || [])].forEach(c => {
            const mainP = isTarget ? (c.rel_path || c.full_path) : (c.full_path || c.rel_path);
            const dataP = isTarget ? c.data_rel_path : (c.data_full_path || c.data_rel_path);
            if (mainP) paths.push(mainP);
            if (dataP) paths.push(dataP);
        });
        await this.deleteLibraryPaths(item.source || 'target', paths, item.title);
    }

    // ============ IMPORT / CONVERT LOCAL FILES (GOD-ONLY) ============

    async addManualImportPath() {
        const inp = document.getElementById('importPathInput');
        const val = inp.value.trim();
        if (!val) return;
        await this.addPathsToImportQueue([val]);
        inp.value = '';
    }

    async pickImportInputs(mode) {
        const paths = await this.pickFilesRaw(mode);
        if (paths.length > 0) await this.addPathsToImportQueue(paths);
    }

    async addPathsToImportQueue(paths) {
        try {
            const res = await fetch('/api/import/inspect', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ paths })
            });
            const data = await this._parseJson(res);
            const errs = [];
            for (const entry of (data.items || [])) {
                if (!entry.ok) { errs.push(`${entry.path}: ${entry.error}`); continue; }
                const info = entry.info;
                if (this.importQueue.some(q => q.path === info.path)) continue;
                this.importQueue.push({ path: info.path, info, title: info.title || '' });
            }
            if (errs.length > 0) this.showNoticePopup('Inspection Notice', errs);
            this.renderImportQueue();
        } catch (err) {
            this.showNoticePopup('Inspect Failed', [err.message]);
        }
    }

    renderImportQueue() {
        const listEl = document.getElementById('importQueueList');
        const count = this.importQueue.length;
        document.getElementById('importQueueCount').textContent = String(count);
        const badge = document.getElementById('importQueueBadge');
        badge.textContent = String(count);
        badge.style.display = count > 0 ? 'inline-flex' : 'none';
        document.getElementById('importDeployBtn').disabled = count === 0;

        if (count === 0) {
            listEl.innerHTML = '<div class="empty-box"><p>Queue is empty. Pick local files or folders above.</p></div>';
            return;
        }

        const labels = {
            xbox360: 'Xbox 360 ISO → GOD',
            xbox360_dlc_disc: 'DLC / Install Disc',
            xbox_og: 'Xbox Original ISO',
            god_folder: 'GOD Folder',
            xbox_og_folder: 'Xbox OG Folder',
            salvia_rom: 'Retro ROM (Salvia)',
            archive: 'Archive (auto)',
            stfs_xbla: 'XBLA',
            stfs_dlc: 'DLC',
            stfs_tu: 'Title Update',
            stfs_god: 'GOD Header',
            stfs_batch: 'STFS Batch',
            multi_bundle: 'Multi-Item Bundle',
        };

        listEl.innerHTML = this.importQueue.map((item, idx) => {
            const info = item.info;
            const badgeText = info.input_type === 'salvia_rom' && info.console_name
                ? `Salvia · ${info.console_name}`
                : (labels[info.input_type] || info.input_type);
            return `
                <div class="list-row-card">
                    <div class="list-row-main">
                        <div class="list-row-top">
                            <span class="badge badge-accent">${this.escapeHtml(badgeText)}</span>
                            ${info.title_id && info.title_id !== '00000000' ? `<span class="file-console">${this.escapeHtml(info.title_id)}</span>` : ''}
                            ${info.embedded_content_count > 0 ? `<span class="badge badge-pack">+${info.embedded_content_count} DLC</span>` : ''}
                            ${info.size ? `<span class="file-size">${this.formatSize(info.size)}</span>` : ''}
                        </div>
                        <input type="text" class="setting-path queue-title-input" style="margin-top: 6px;" data-queue-idx="${idx}" value="${this.escapeHtml(item.title)}" placeholder="Title">
                        <div class="comp-path" title="${this.escapeHtml(item.path)}">${this.escapeHtml(item.path)}</div>
                    </div>
                    <button type="button" class="btn btn-sm btn-outline" data-rm-import="${idx}">&times;</button>
                </div>
            `;
        }).join('');
    }

    async startImportDeploy() {
        if (this.importQueue.length === 0 || this.importPoll) return;
        const box = document.getElementById('importProgressBox');
        box.style.display = 'block';
        document.getElementById('importFill').style.width = '0%';
        document.getElementById('importCountText').textContent = `0 / ${this.importQueue.length}`;
        document.getElementById('importStatusText').textContent = 'Starting...';
        document.getElementById('importStageText').textContent = '';
        document.getElementById('importErrors').style.display = 'none';
        document.getElementById('importErrorList').innerHTML = '';

        const deployBtn = document.getElementById('importDeployBtn');
        const clearBtn = document.getElementById('importClearBtn');
        deployBtn.disabled = true;
        clearBtn.disabled = true;

        const cancelBtn = document.getElementById('importCancelBtn');
        cancelBtn.style.display = 'inline-flex';
        cancelBtn.disabled = false;

        try {
            const res = await fetch('/api/import/deploy', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ items: this.importQueue.map(q => ({ path: q.path, title: q.title })) })
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Deploy failed');
            this.importJobId = data.job_id;
            this.pollImportDeploy();
        } catch (err) {
            document.getElementById('importStatusText').textContent = `Error: ${err.message}`;
            cancelBtn.style.display = 'none';
            deployBtn.disabled = this.importQueue.length === 0;
            clearBtn.disabled = false;
        }
    }

    async cancelImportDeploy() {
        if (!this.importJobId) return;
        document.getElementById('importCancelBtn').disabled = true;
        await fetch(`/api/import/cancel/${encodeURIComponent(this.importJobId)}`, { method: 'POST' });
    }

    pollImportDeploy() {
        if (this.importPoll) clearInterval(this.importPoll);
        let consecutiveErrors = 0;
        let inFlight = false;
        const _abortPoll = (msg) => {
            clearInterval(this.importPoll);
            this.importPoll = null;
            const cBtn = document.getElementById('importCancelBtn');
            const clBtn = document.getElementById('importClearBtn');
            const dBtn = document.getElementById('importDeployBtn');
            if (cBtn) cBtn.style.display = 'none';
            if (clBtn) clBtn.disabled = false;
            if (dBtn) dBtn.disabled = this.importQueue.length === 0;
            const st = document.getElementById('importStatusText');
            if (st && msg) st.textContent = msg;
        };
        const poll = async () => {
            if (inFlight) return;
            inFlight = true;
            try {
            const res = await fetch(`/api/import/status/${encodeURIComponent(this.importJobId)}`);
            if (!res.ok) { _abortPoll(`Import status stopped (HTTP ${res.status}).`); return; }
            const data = await this._parseJson(res);
            consecutiveErrors = 0;

            let eff = data.progress;
            if (data.status === 'running' && data.stage_total > 0) eff += Math.min(0.99, data.stage_bytes / data.stage_total);
            const pct = data.total > 0 ? Math.min(100, (eff / data.total) * 100) : 0;
            document.getElementById('importFill').style.width = `${pct.toFixed(1)}%`;
            document.getElementById('importCountText').textContent = `${data.progress} / ${data.total}`;
            if (data.current_item) {
                const b = data.stage_total > 0 ? ` (${this.formatSize(data.stage_bytes)} / ${this.formatSize(data.stage_total)})` : '';
                document.getElementById('importStatusText').textContent = data.current_item;
                document.getElementById('importStageText').textContent = `${data.stage}${b}`;
            }

            if (data.errors && data.errors.length > 0) {
                document.getElementById('importErrors').style.display = 'block';
                document.getElementById('importErrorList').innerHTML = data.errors.map(e =>
                    `<li><strong>${this.escapeHtml(e.path)}</strong>: ${this.escapeHtml(e.error)}</li>`
                ).join('');
            }

            if (data.status === 'completed' || data.status === 'cancelled') {
                clearInterval(this.importPoll);
                this.importPoll = null;
                document.getElementById('importCancelBtn').style.display = 'none';
                document.getElementById('importClearBtn').disabled = false;
                document.getElementById('importDeployBtn').disabled = this.importQueue.length === 0;
                document.getElementById('importStageText').textContent = '';
                document.getElementById('importStatusText').textContent = data.status === 'cancelled'
                    ? 'Cancelled.'
                    : `Finished! Installed ${data.deployed.length} item(s).`;
                if (data.status === 'completed' && data.errors.length === 0) {
                    this.importQueue = [];
                    this.renderImportQueue();
                }
                this.loadLibrary();
            }
            } catch (err) {
                consecutiveErrors += 1;
                console.error('Import status poll error:', err);
                if (consecutiveErrors >= 5) {
                    _abortPoll('Lost connection to import job.');
                }
            } finally {
                inFlight = false;
            }
        };
        poll();
        this.importPoll = setInterval(poll, 1000);
    }

    // ============ DRIVE BUILDER & ORIGINAL XBOX HddX ============

    _updateFormatAdminHint() {
        const hint = document.getElementById('drvFormatAdminHint');
        if (!hint) return;
        const armed = document.getElementById('drvFormatFirst')?.checked;
        const env = this.driveEnvInfo;
        if (armed && env && env.is_windows && !env.is_admin) {
            hint.textContent = env.is_frozen
                ? 'Administrator privileges are required to format drives on Windows. Right-click the 360Central system tray icon and choose "Restart as Administrator" (or run 360Central.exe as Administrator).'
                : 'Administrator privileges are required to format drives on Windows. Restart your terminal as Administrator and relaunch 360Central.';
            hint.style.display = 'block';
        } else {
            hint.textContent = '';
            hint.style.display = 'none';
        }
    }

    _formatElapsedSec(sec) {
        const s = Math.max(0, Math.floor(Number(sec) || 0));
        const m = Math.floor(s / 60);
        const rem = s % 60;
        return `${m}:${String(rem).padStart(2, '0')}`;
    }

    async inspectBuilderDrive() {
        const path = document.getElementById('drvPath').value.trim();
        const out = document.getElementById('drvInspectResult');
        if (!path) return;
        try {
            const res = await fetch('/api/drive/inspect', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ drive_path: path })
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Inspect failed');

            this.driveEnvInfo = {
                is_windows: Boolean(data.is_windows),
                is_admin: Boolean(data.is_admin),
                is_frozen: Boolean(data.is_frozen),
            };
            this._updateFormatAdminHint();

            const fmtNote = data.needs_fat32_format ? ' (FAT32 format recommended for 360)' : ' (FAT32 ready)';
            const safeNote = data.safe_to_format ? '' : ` — ${data.safety_note}`;
            out.textContent = `FS: ${data.filesystem}${fmtNote} • ${this.formatSize(data.free_bytes)} free / ${this.formatSize(data.total_bytes)}${safeNote}`;
            out.className = `hint-line ${data.safe_to_format ? 'success' : 'error'}`;
        } catch (err) {
            out.textContent = err.message;
            out.className = 'hint-line error';
        }
    }

    async checkActiveDriveBuild() {
        if (this.driveBuildPoll) return;
        try {
            const res = await fetch('/api/drive/build/active');
            if (!res.ok) return;
            const data = await this._parseJson(res);
            if (data.active && data.job && data.job.job_id) {
                this.driveBuildJobId = data.job.job_id;
                const buildBtn = document.getElementById('drvBuildBtn');
                if (buildBtn) buildBtn.disabled = true;
                this.renderDriveBuildProgress(data.job);
                this.pollDriveBuild();
            }
        } catch (_) {
            // ignore transient check failure
        }
    }

    renderDriveBuildProgress(job) {
        const out = document.getElementById('drvBuildOutput');
        if (!out || !job) return;
        const pct = Math.max(0, Math.min(100, Number(job.percent) || 0));
        const elapsed = this._formatElapsedSec(job.elapsed_sec || 0);
        const stage = job.stage || 'Building playable drive...';
        const detail = job.detail || '';
        const logs = Array.isArray(job.logs) ? job.logs : [];
        const isRunning = job.status === 'running' || job.status === 'cancelling';
        const isCancelling = job.status === 'cancelling';
        const cancelDisabled = isCancelling || job.cancellable === false;
        const cancelTitle = job.cancellable === false
            ? 'Cannot cancel while disk formatting is in progress'
            : 'Cancel this drive build';

        out.innerHTML = `
            <div class="drive-build-progress">
                <div class="drive-build-header">
                    <div class="drive-build-stage">
                        ${isRunning ? '<span class="spinner"></span>' : ''}
                        <span>${this.escapeHtml(stage)}</span>
                    </div>
                    <div class="drive-build-meta">
                        <span>${pct}%</span>
                        <span>•</span>
                        <span>${elapsed}</span>
                        ${isRunning ? `<button type="button" class="btn btn-sm btn-outline" id="drvCancelBuildBtn" ${cancelDisabled ? 'disabled' : ''} title="${this.escapeHtml(cancelTitle)}">${isCancelling ? 'Cancelling...' : 'Cancel'}</button>` : ''}
                    </div>
                </div>
                <div class="progress-bar">
                    <div class="progress-fill" style="width: ${pct}%;"></div>
                </div>
                ${detail ? `<div class="drive-build-detail">${this.escapeHtml(detail)}</div>` : ''}
                <pre class="drive-build-log" id="drvBuildLiveLog">${this.escapeHtml(logs.join('\n') || 'Starting...')}</pre>
            </div>
        `;

        const logEl = document.getElementById('drvBuildLiveLog');
        if (logEl) logEl.scrollTop = logEl.scrollHeight;
        document.getElementById('drvCancelBuildBtn')?.addEventListener('click', () => this.cancelDriveBuild());
    }

    async cancelDriveBuild() {
        const jobId = this.driveBuildJobId;
        if (!jobId) return;
        const btn = document.getElementById('drvCancelBuildBtn');
        if (btn) {
            btn.disabled = true;
            btn.textContent = 'Cancelling...';
        }
        try {
            await fetch(`/api/drive/build/${encodeURIComponent(jobId)}/cancel`, { method: 'POST' });
        } catch (_) {
            // poll loop will reflect state
        }
    }

    pollDriveBuild() {
        if (this.driveBuildPoll) {
            clearInterval(this.driveBuildPoll);
            this.driveBuildPoll = null;
        }
        const jobId = this.driveBuildJobId;
        if (!jobId) return;

        let consecutiveErrors = 0;
        const tick = async () => {
            try {
                const res = await fetch(`/api/drive/build/${encodeURIComponent(jobId)}`);
                if (!res.ok) {
                    consecutiveErrors += 1;
                    if (consecutiveErrors >= 5) {
                        clearInterval(this.driveBuildPoll);
                        this.driveBuildPoll = null;
                        const buildBtn = document.getElementById('drvBuildBtn');
                        if (buildBtn) buildBtn.disabled = false;
                        const out = document.getElementById('drvBuildOutput');
                        if (out) out.innerHTML = '<div class="error-inline">Lost connection to Drive Builder job status.</div>';
                    }
                    return;
                }
                consecutiveErrors = 0;
                const job = await this._parseJson(res);

                if (job.status === 'running' || job.status === 'cancelling') {
                    this.renderDriveBuildProgress(job);
                    return;
                }

                clearInterval(this.driveBuildPoll);
                this.driveBuildPoll = null;
                this.driveBuildJobId = null;
                const buildBtn = document.getElementById('drvBuildBtn');
                if (buildBtn) buildBtn.disabled = false;
                const out = document.getElementById('drvBuildOutput');

                if (job.status === 'completed' && job.result) {
                    const data = job.result;
                    if (data.drive_root) {
                        document.getElementById('drvPath').value = data.drive_root;
                    }
                    const warnHtml = data.warnings && data.warnings.length > 0
                        ? `<div class="restricted-notice" style="margin-top: 8px;">${data.warnings.map(w => `<div>${this.escapeHtml(w)}</div>`).join('')}</div>`
                        : '';
                    const elapsed = this._formatElapsedSec(job.elapsed_sec || 0);
                    out.innerHTML = `
                        <div class="success-box">
                            <strong>Playable drive ready: ${this.escapeHtml(data.drive_root)}</strong>
                            <span class="hint-line" style="margin-left: 8px;">Completed in ${elapsed}</span>
                            <ul>${(data.steps || []).map(s => `<li>${this.escapeHtml(s)}</li>`).join('')}</ul>
                            ${warnHtml}
                        </div>
                    `;

                    document.getElementById('drvFormatFirst').checked = false;
                    document.getElementById('drvFormatBox')?.classList.remove('armed');
                    document.getElementById('drvFormatConfirmWrap').style.display = 'none';
                    document.getElementById('drvFormatConfirmInput').value = '';
                    this._updateFormatAdminHint();

                    await this.loadPathsAndTarget();
                    this.loadLibrary();
                    this.loadSalviaBridgeStatus();
                    this.loadCompanionServerConfig();
                } else {
                    const logs = Array.isArray(job.logs) ? job.logs : [];
                    const msg = job.status === 'cancelled'
                        ? 'Drive build was cancelled.'
                        : (job.error || 'Drive build failed.');
                    const logHtml = logs.length > 0
                        ? `<pre class="drive-build-log" style="margin-top: 8px;">${this.escapeHtml(logs.join('\n'))}</pre>`
                        : '';
                    out.innerHTML = `<div class="error-inline">${this.escapeHtml(msg)}</div>${logHtml}`;
                }
            } catch (_) {
                consecutiveErrors += 1;
                if (consecutiveErrors >= 5) {
                    clearInterval(this.driveBuildPoll);
                    this.driveBuildPoll = null;
                    if (btn) btn.disabled = false;
                    if (cancelBtn) cancelBtn.style.display = 'none';
                    if (out) out.innerHTML = '<div class="error-inline">Lost connection to Drive Builder status.</div>';
                }
            }
        };

        tick();
        this.driveBuildPoll = setInterval(tick, 500);
    }

    async runDriveBuilder() {
        const out = document.getElementById('drvBuildOutput');
        const drivePath = document.getElementById('drvPath').value.trim();
        if (!drivePath) {
            out.innerHTML = '<div class="error-inline">Select a USB drive or external HDD first.</div>';
            return;
        }

        const formatFirst = document.getElementById('drvFormatFirst').checked;
        let formatConfirmed = false;
        if (formatFirst) {
            const typed = document.getElementById('drvFormatConfirmInput').value.trim().toUpperCase();
            if (typed !== 'FORMAT') {
                out.innerHTML = '<div class="error-inline">Type FORMAT in the confirmation box to wipe and format the drive.</div>';
                return;
            }
            if (!confirm(`WARNING: ALL DATA on "${drivePath}" will be permanently erased and formatted as FAT32. Continue?`)) {
                return;
            }
            formatConfirmed = true;
        }

        const buildBtn = document.getElementById('drvBuildBtn');
        buildBtn.disabled = true;
        this.renderDriveBuildProgress({
            status: 'running',
            stage: 'Starting Drive Builder...',
            detail: `Target: ${drivePath}`,
            percent: 1,
            elapsed_sec: 0,
            cancellable: !formatFirst,
            logs: [`Starting playable drive build for ${drivePath}...`],
        });

        try {
            const res = await fetch('/api/drive/build', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({
                    drive_path: drivePath,
                    format_first: formatFirst,
                    format_confirmed: formatConfirmed,
                    volume_label: document.getElementById('drvLabel').value.trim() || 'XBOX360',
                    exploit: document.getElementById('drvExploit').value,
                    bootstrap: document.getElementById('drvBootstrap').value,
                    include_360central: document.getElementById('drvInc360Central')?.checked ?? true,
                    include_aurora: document.getElementById('drvIncAurora').checked,
                    include_salvia: document.getElementById('drvIncSalvia').checked,
                    include_salvia_bios: document.getElementById('drvIncludeBios')?.checked ?? true,
                    bios_query: document.getElementById('ovBiosQuery')?.value.trim() || '',
                    salvia_mode: document.getElementById('drvSalviaMode')?.value || 'direct_boot',
                    include_xexmenu: document.getElementById('drvIncXexMenu').checked,
                    include_nandflasher: document.getElementById('drvIncNandFlasher').checked,
                    sync_covers: document.getElementById('drvSyncCovers')?.checked ?? false,
                    preconfig_pc: document.getElementById('drvPreconfigPc')?.checked ?? true,
                    default_boot: document.getElementById('drvDefaultBoot').value,
                    auto_map_paths: document.getElementById('drvAutoMap').checked,
                    local_overrides: {
                        exploit: document.getElementById('ovExploit').value.trim(),
                        bootstrap: document.getElementById('ovBootstrap').value.trim(),
                        dashboard: document.getElementById('ovDashboard')?.value.trim() || '',
                        aurora: document.getElementById('ovAurora').value.trim(),
                        salvia: document.getElementById('ovSalvia').value.trim(),
                        salvia_direct_boot: document.getElementById('ovSalviaDirectBoot')?.value.trim() || '',
                        salvia_bios: document.getElementById('ovSalviaBios')?.value.trim() || '',
                        xexmenu: document.getElementById('ovXexMenu')?.value.trim() || '',
                        nandflasher: document.getElementById('ovNandFlasher')?.value.trim() || '',
                        system_update: document.getElementById('ovSysUpdate').value.trim(),
                        custom_homebrew: document.getElementById('ovCustomHb').value.trim(),
                    }
                })
            });
            const rawText = await res.text();
            let data = {};
            try {
                data = rawText ? JSON.parse(rawText) : {};
            } catch (_) {
                throw new Error(`Server returned HTTP ${res.status} (non-JSON response). Please check the app log or restart 360Central.`);
            }
            if (!res.ok) throw new Error(data.error || `Drive build failed (HTTP ${res.status})`);

            if (data.job_id) {
                this.driveBuildJobId = data.job_id;
                if (document.getElementById('drvPreconfigPc')?.checked ?? true) {
                    // PC Companion Bridge & Stream Receiver auto-started on the backend — refresh live badges!
                    this.loadCompanionServerConfig();
                    this.loadStreamReceiverStatus();
                }
                this.renderDriveBuildProgress(data);
                this.pollDriveBuild();
                return;
            }

            // Backwards-compatible fallback if a synchronous response is ever returned
            buildBtn.disabled = false;
            out.innerHTML = `<div class="success-box"><strong>Playable drive ready: ${this.escapeHtml(data.drive_root || drivePath)}</strong></div>`;
        } catch (err) {
            out.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
            buildBtn.disabled = false;
        }
    }

    async checkOgCompatStatus() {
        const box = document.getElementById('ogStatusBox');
        box.innerHTML = '<div class="loading-inline"><span class="spinner"></span> Inspecting target for HddX partition...</div>';
        try {
            const res = await fetch('/api/og/compat-status');
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Status check failed');

            const pill = data.compat_files_present
                ? '<span class="status-pill status-completed">Compatibility Ready</span>'
                : (data.hddx_detected
                    ? '<span class="status-pill status-cancelled">HddX Found — Needs Files</span>'
                    : '<span class="status-pill status-error">HddX Partition Missing / Not Mounted</span>');

            box.innerHTML = `
                <div class="list-row-top" style="margin-bottom: 6px;">
                    ${pill}
                    <span class="file-console">${this.escapeHtml((data.target_type || 'local').toUpperCase())}</span>
                    ${data.filesystem ? `<span class="badge badge-guest">${this.escapeHtml(data.filesystem)}</span>` : ''}
                </div>
                <p class="subtitle">${this.escapeHtml(data.note)}</p>
            `;
        } catch (err) {
            box.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
        }
    }

    async installOgCompat() {
        const out = document.getElementById('ogCompatOutput');
        const compatZip = document.getElementById('ogCompatZip').value.trim();
        const fixerZip = document.getElementById('ogFixerZip').value.trim();
        if (!compatZip && !fixerZip) {
            out.innerHTML = '<div class="error-inline">Select a Compatibility .zip or HddCompatPartitionFixer .zip first.</div>';
            return;
        }
        const btn = document.getElementById('ogDeployCompatBtn');
        btn.disabled = true;
        out.innerHTML = '<div class="loading-inline"><span class="spinner"></span> Installing Original Xbox compatibility files...</div>';
        try {
            const res = await fetch('/api/og/compat-install', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ compat_zip: compatZip, fixer_zip: fixerZip })
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Install failed');
            out.innerHTML = `<div class="success-box"><ul>${(data.steps || []).map(s => `<li>${this.escapeHtml(s)}</li>`).join('')}</ul></div>`;
            this.checkOgCompatStatus();
        } catch (err) {
            out.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
        } finally {
            btn.disabled = false;
        }
    }

    // ============ 360CENTRAL XBOX 360 DASHBOARD (XDK BUILD & DEPLOY) ============

    async loadDashboardToolchain() {
        const badge = document.getElementById('dashToolchainBadge');
        const box = document.getElementById('dashToolchainBox');
        const buildBtn = document.getElementById('dashBuildXexBtn');
        if (!badge || !box) return;

        badge.textContent = 'Checking...';
        badge.className = 'dash-toolchain-badge';
        try {
            const res = await fetch('/api/dashboard/toolchain');
            const tc = await this._parseJson(res);
            if (!res.ok) throw new Error(tc.error || 'Toolchain check failed');
            this.dashToolchain = tc;

            if (tc.can_build_locally) {
                badge.textContent = tc.toolchain_kind === 'xsdk'
                    ? 'xsdk Ready'
                    : (tc.toolchain_kind === 'xsdk-wsl' ? 'xsdk (WSL2) Ready' : 'XDK Ready');
                badge.className = 'dash-toolchain-badge ready';
                if (buildBtn) buildBtn.disabled = false;
            } else {
                badge.textContent = 'Prebuilt Auto-Download';
                badge.className = 'dash-toolchain-badge ready';
                if (buildBtn) buildBtn.disabled = true;
            }

            const chips = [
                `<span class="badge badge-guest">OS: ${this.escapeHtml(tc.platform || 'Unknown')}</span>`,
                tc.xsdk_root
                    ? `<span class="status-pill status-completed">xsdk (${tc.toolchain_kind === 'xsdk-wsl' ? 'WSL2' : 'Linux'})</span>`
                    : (tc.xedk_dir
                        ? `<span class="status-pill status-completed">XEDK Detected</span>`
                        : `<span class="badge badge-guest">Auto-Download Release</span>`),
                tc.local_package_path
                    ? `<span class="status-pill status-completed">Local Package Ready (${this.formatSize(tc.local_package_size || 0)})</span>`
                    : `<span class="badge badge-guest">Uses GitHub Release Package</span>`,
            ];

            box.innerHTML = `
                <div class="list-row-top" style="margin-bottom: 6px; flex-wrap: wrap;">
                    ${chips.join('')}
                </div>
                <p class="subtitle">${this.escapeHtml(tc.note || '')}</p>
                ${tc.local_package_path ? `<div class="comp-path" style="margin-top: 4px;" title="${this.escapeHtml(tc.local_package_path)}">Package: ${this.escapeHtml(tc.local_package_path)}</div>` : ''}
            `;
            this.loadSalviaBridgeStatus();
            this.loadCompanionServerConfig();
            this.loadStreamReceiverStatus();
        } catch (err) {
            badge.textContent = 'Check Failed';
            badge.className = 'dash-toolchain-badge missing';
            box.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
        }
    }

    _getQuickStartTourSteps() {
        return [
            {
                view: 'builder',
                builderTab: 'drive',
                selector: '#drvPath',
                expandParent: '.form-group',
                title: '1. Build Your Playable USB Drive',
                body: 'Plug in a USB drive or external HDD, pick it here, and click Build Playable Drive below. It installs the dashboard, retro emulators, BIOS files, and all folders automatically.',
            },
            {
                view: 'discover',
                selector: '#viewDiscover .discover-card',
                title: '2. Discover Games & Add-ons',
                body: 'Search 42+ consoles on Internet Archive (games, packs, DLCs & Title Updates). Keep Auto-sort ON to convert Xbox 360 ISOs to GOD and sort every ROM automatically.',
            },
            {
                view: 'import',
                selector: '#viewImport .search-box',
                title: '3. Import Games You Already Own',
                body: 'Drop local Xbox 360 ISOs, Original Xbox games, or retro ROMs here — 360Central converts and installs them straight into the right folders.',
            },
            {
                view: 'library',
                selector: '#viewLibrary .panel-header-row',
                title: '4. Browse Your Installed Library',
                body: 'All installed Xbox 360, Original Xbox, and retro games show up here with auto-fetched cover art, file details, and Title Update / DLC lookups.',
            },
            {
                view: 'stream',
                selector: '#viewStream .dash-build-panel',
                title: '5. Audio, Video, OBS & PC Link',
                body: 'Play Xbox 360 audio on your PC or Bluetooth headphones, watch live video, set up OBS Studio, or pair your Xbox 360 over Wi-Fi/Ethernet right here.',
            },
            {
                view: 'builder',
                builderTab: 'drive',
                selector: '[data-builder-tab="advanced"]',
                title: '6. Where to Find Advanced Settings',
                body: 'Power-user tools (custom XDK builds, Aurora migration, and Original Xbox HddX) live under Advanced right here — and manual folder paths or optional AI settings live in the Profile menu top-right.',
            },
        ];
    }

    maybeShowFirstUseGuide() {
        try {
            if (localStorage.getItem('c360_quickstart_seen_v1')) return;
            setTimeout(() => this.startQuickStartTour(false), 320);
        } catch (_) {}
    }

    startQuickStartTour(force = true) {
        if (!force) {
            try {
                if (localStorage.getItem('c360_quickstart_seen_v1')) return;
            } catch (_) {}
        }
        this._tourSteps = this._getQuickStartTourSteps();
        this._tourIndex = 0;
        this._tourActive = true;
        const overlay = document.getElementById('tourOverlay');
        if (!overlay) return;
        overlay.classList.add('active');
        overlay.setAttribute('aria-hidden', 'false');

        if (!this._tourRepositionBound) {
            this._tourRepositionBound = () => {
                if (this._tourActive) this._positionQuickStartTour();
            };
            this._tourKeyBound = (e) => {
                if (!this._tourActive) return;
                if (e.key === 'Escape') this.endQuickStartTour();
                else if (e.key === 'ArrowRight' || e.key === 'Enter') {
                    e.preventDefault();
                    this.stepQuickStartTour(1);
                } else if (e.key === 'ArrowLeft') {
                    e.preventDefault();
                    this.stepQuickStartTour(-1);
                }
            };
        }
        window.addEventListener('resize', this._tourRepositionBound);
        window.addEventListener('scroll', this._tourRepositionBound, true);
        window.addEventListener('keydown', this._tourKeyBound);

        this._renderQuickStartTourStep();
    }

    stepQuickStartTour(delta) {
        if (!this._tourActive || !this._tourSteps) return;
        const next = this._tourIndex + delta;
        if (next < 0) return;
        if (next >= this._tourSteps.length) {
            this.endQuickStartTour();
            return;
        }
        this._tourIndex = next;
        this._renderQuickStartTourStep();
    }

    endQuickStartTour() {
        this._tourActive = false;
        try {
            localStorage.setItem('c360_quickstart_seen_v1', '1');
        } catch (_) {}
        const overlay = document.getElementById('tourOverlay');
        if (overlay) {
            overlay.classList.remove('active');
            overlay.setAttribute('aria-hidden', 'true');
        }
        if (this._tourRepositionBound) {
            window.removeEventListener('resize', this._tourRepositionBound);
            window.removeEventListener('scroll', this._tourRepositionBound, true);
        }
        if (this._tourKeyBound) {
            window.removeEventListener('keydown', this._tourKeyBound);
        }
    }

    _resolveTourTarget(step) {
        if (!step || !step.selector) return null;
        let el = document.querySelector(step.selector);
        if (el && step.expandParent) {
            const parent = el.closest(step.expandParent);
            if (parent) el = parent;
        }
        return el;
    }

    _renderQuickStartTourStep() {
        const steps = this._tourSteps || [];
        const step = steps[this._tourIndex];
        if (!step) return;

        if (step.view && this.activeView !== step.view) {
            this.switchView(step.view);
        }
        if (step.view === 'builder' && step.builderTab) {
            this.switchBuilderSubtab(step.builderTab);
        }

        const total = steps.length;
        const idx = this._tourIndex;
        const counter = document.getElementById('tourStepCounter');
        const titleEl = document.getElementById('tourTitle');
        const bodyEl = document.getElementById('tourBody');
        const dotsEl = document.getElementById('tourDots');
        const backBtn = document.getElementById('tourBackBtn');
        const nextBtn = document.getElementById('tourNextBtn');

        if (counter) counter.textContent = `Step ${idx + 1} of ${total}`;
        if (titleEl) titleEl.textContent = step.title;
        if (bodyEl) bodyEl.textContent = step.body;
        if (dotsEl) {
            dotsEl.innerHTML = steps.map((_, i) =>
                `<span class="tour-dot ${i === idx ? 'active' : ''}"></span>`
            ).join('');
        }
        if (backBtn) backBtn.style.display = idx > 0 ? 'inline-flex' : 'none';
        if (nextBtn) nextBtn.textContent = idx === total - 1 ? 'Done' : 'Next';

        // Scroll target cleanly into view and position spotlight after layout settles
        requestAnimationFrame(() => {
            const target = this._resolveTourTarget(step);
            if (target && target.scrollIntoView) {
                target.scrollIntoView({ behavior: 'smooth', block: 'center', inline: 'nearest' });
            }
            this._positionQuickStartTour();
            setTimeout(() => {
                if (this._tourActive) this._positionQuickStartTour();
            }, 260);
        });
    }

    _positionQuickStartTour() {
        const step = (this._tourSteps || [])[this._tourIndex];
        const spot = document.getElementById('tourSpotlight');
        const pop = document.getElementById('tourPopover');
        if (!step || !spot || !pop) return;

        const target = this._resolveTourTarget(step);
        const vw = window.innerWidth;
        const vh = window.innerHeight;
        const pad = 8;

        let rect;
        if (target) {
            const r = target.getBoundingClientRect();
            const top = Math.max(8, r.top - pad);
            const left = Math.max(8, r.left - pad);
            const width = Math.min(vw - left - 8, r.width + pad * 2);
            const height = Math.min(vh - top - 8, Math.min(r.height + pad * 2, vh * 0.62));
            rect = { top, left, width: Math.max(40, width), height: Math.max(36, height) };
        } else {
            rect = { top: vh * 0.25, left: vw * 0.25, width: vw * 0.5, height: 120 };
        }

        spot.style.top = `${Math.round(rect.top)}px`;
        spot.style.left = `${Math.round(rect.left)}px`;
        spot.style.width = `${Math.round(rect.width)}px`;
        spot.style.height = `${Math.round(rect.height)}px`;

        const popRect = pop.getBoundingClientRect();
        const popW = popRect.width || Math.min(370, vw - 28);
        const popH = popRect.height || 185;
        const gap = 14;

        let popTop = rect.top + rect.height + gap;
        if (popTop + popH > vh - 14) {
            const above = rect.top - popH - gap;
            popTop = above >= 14 ? above : Math.max(14, vh - popH - 14);
        }
        let popLeft = rect.left + (rect.width / 2) - (popW / 2);
        popLeft = Math.max(14, Math.min(vw - popW - 14, popLeft));

        pop.style.top = `${Math.round(popTop)}px`;
        pop.style.left = `${Math.round(popLeft)}px`;
    }

    switchBuilderSubtab(tabKey = 'drive') {
        this.activeBuilderTab = tabKey || 'drive';
        document.querySelectorAll('.builder-subtab').forEach(btn => {
            const active = btn.dataset.builderTab === this.activeBuilderTab;
            btn.classList.toggle('active', active);
            btn.setAttribute('aria-selected', active ? 'true' : 'false');
        });
        document.querySelectorAll('.builder-pane').forEach(pane => {
            pane.style.display = pane.dataset.builderPane === this.activeBuilderTab ? 'flex' : 'none';
        });
        if (this.activeBuilderTab === 'advanced') {
            this.loadDashboardToolchain();
        }
    }

    _updateBuilderCompanionDot() {
        const live = Boolean(
            (this.companionConfig && this.companionConfig.enabled) ||
            (this.streamRxState && this.streamRxState.running)
        );
        const navDot = document.getElementById('streamNavDot');
        if (navDot) {
            navDot.classList.toggle('on', live);
            navDot.title = live ? 'PC Companion & Streaming active' : 'PC Companion & Streaming idle';
        }
    }

    async loadSalviaBridgeStatus() {
        const box = document.getElementById('salviaBridgeStatusBox');
        if (!box) return;
        try {
            const drivePath = document.getElementById('drvPath')?.value.trim() || '';
            const qs = drivePath ? `?drive_path=${encodeURIComponent(drivePath)}` : '';
            const res = await fetch(`/api/salvia/bridge-status${qs}`);
            const st = await this._parseJson(res);
            if (!res.ok) throw new Error(st.error || 'Salvia bridge check failed');

            const modePill = st.mode === 'direct_boot'
                ? '<span class="status-pill status-completed">Salvia Direct-Boot Ready</span>'
                : (st.mode === 'stock'
                    ? '<span class="status-pill status-cancelled">Salvia Stock Fallback (Menu Mode)</span>'
                    : (st.mode === 'disconnected'
                        ? '<span class="badge badge-guest">Drive Not Connected</span>'
                        : '<span class="badge badge-guest">Salvia Not Installed on Target</span>'));
            const pkgPill = st.local_direct_boot_pkg
                ? `<span class="status-pill status-completed">Local Direct-Boot ZIP Ready (${this.formatSize(st.local_direct_boot_pkg_size || 0)})</span>`
                : '<span class="badge badge-guest">salvia-bridge/direct_boot.patch</span>';

            box.innerHTML = `
                <div class="list-row-top" style="margin-bottom: 6px; flex-wrap: wrap;">
                    ${modePill}
                    ${pkgPill}
                </div>
                <p class="subtitle">${this.escapeHtml(st.note || '')}</p>
            `;
        } catch (err) {
            box.innerHTML = `<div class="subtitle">Salvia bridge status unavailable: ${this.escapeHtml(err.message)}</div>`;
        }
    }

    async startDashboardBuild() {
        const buildBtn = document.getElementById('dashBuildXexBtn');
        const logBox = document.getElementById('dashBuildLogBox');
        const out = document.getElementById('dashDeployOutput');
        const configuration = document.getElementById('dashBuildConfig')?.value || 'Release';

        if (buildBtn) buildBtn.disabled = true;
        if (out) out.innerHTML = '';
        if (logBox) {
            logBox.style.display = 'block';
            logBox.textContent = `Starting XDK MSBuild (${configuration})...\n`;
        }

        try {
            const res = await fetch('/api/dashboard/build', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ configuration })
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Failed to start XDK build');

            this.dashBuildJobId = data.job_id;
            this.pollDashboardBuild();
        } catch (err) {
            if (out) out.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
            if (buildBtn && this.dashToolchain?.can_build_locally) buildBtn.disabled = false;
        }
    }

    pollDashboardBuild() {
        if (this.dashBuildPoll) {
            clearInterval(this.dashBuildPoll);
            this.dashBuildPoll = null;
        }
        const jobId = this.dashBuildJobId;
        if (!jobId) return;

        let errCount = 0;
        let inFlight = false;
        const tick = async () => {
            if (inFlight) return;
            inFlight = true;
            try {
                const res = await fetch(`/api/dashboard/build/${encodeURIComponent(jobId)}`);
                if (!res.ok) {
                    errCount += 1;
                    if (errCount >= 4 || res.status === 404) {
                        clearInterval(this.dashBuildPoll);
                        this.dashBuildPoll = null;
                        const bBtn = document.getElementById('dashBuildXexBtn');
                        if (bBtn) bBtn.disabled = false;
                    }
                    return;
                }
                errCount = 0;
                const job = await this._parseJson(res);
                const logBox = document.getElementById('dashBuildLogBox');
                const out = document.getElementById('dashDeployOutput');
                const buildBtn = document.getElementById('dashBuildXexBtn');

                if (logBox) {
                    logBox.style.display = 'block';
                    logBox.textContent = (job.logs || []).join('\n');
                    logBox.scrollTop = logBox.scrollHeight;
                }

                if (job.status !== 'running') {
                    clearInterval(this.dashBuildPoll);
                    this.dashBuildPoll = null;
                    if (buildBtn) buildBtn.disabled = !this.dashToolchain?.can_build_locally;

                    if (job.status === 'completed') {
                        if (out) {
                            out.innerHTML = `<div class="success-box"><strong>Build complete!</strong> Ready to deploy: <code>${this.escapeHtml(job.package_path || 'dist/360Central-Xbox360.zip')}</code></div>`;
                        }
                        await this.loadDashboardToolchain();
                    } else {
                        if (out) {
                            out.innerHTML = `<div class="error-inline">${this.escapeHtml(job.error || 'XDK build failed.')}</div>`;
                        }
                    }
                }
            } catch (err) {
                console.error('Dashboard build poll error:', err);
                errCount += 1;
                if (errCount >= 5) {
                    clearInterval(this.dashBuildPoll);
                    this.dashBuildPoll = null;
                    const bBtn = document.getElementById('dashBuildXexBtn');
                    if (bBtn) bBtn.disabled = false;
                }
            } finally {
                inFlight = false;
            }
        };

        tick();
        this.dashBuildPoll = setInterval(tick, 1000);
    }

    async deployDashboardToDrive() {
        const out = document.getElementById('dashDeployOutput');
        const btn = document.getElementById('dashDeployDashBtn');
        const customPkg = document.getElementById('dashCustomPkgInput')?.value.trim() || '';
        const driveRoot = document.getElementById('drvPath')?.value.trim() || '';
        const setDefaultBoot = Boolean(document.getElementById('dashSetDefaultBoot')?.checked);

        if (btn) btn.disabled = true;
        if (out) out.innerHTML = '<div class="loading-inline"><span class="spinner"></span> Validating XEX2 and deploying 360Central Dashboard...</div>';

        try {
            const res = await fetch('/api/dashboard/deploy', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({
                    package_path: customPkg,
                    drive_root: driveRoot,
                    set_default_boot: setDefaultBoot,
                    backup_launch_ini: true,
                })
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Dashboard deploy failed');

            if (out) {
                out.innerHTML = `
                    <div class="success-box">
                        <strong>360Central Dashboard deployed to ${this.escapeHtml(data.deployed_to || 'Apps/360Central')}</strong>
                        (Title ID: <code>${this.escapeHtml(data.title_id || '360C0001')}</code>, ${this.formatSize(data.xex_size || 0)})
                        <ul>${(data.steps || []).map(s => `<li>${this.escapeHtml(s)}</li>`).join('')}</ul>
                    </div>
                `;
            }
            this.inspectAuroraMigration();
        } catch (err) {
            if (out) out.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
        } finally {
            if (btn) btn.disabled = false;
        }
    }

    async inspectAuroraMigration() {
        const preview = document.getElementById('dashMigrationPreview');
        if (!preview) return;
        const driveRoot = document.getElementById('drvPath')?.value.trim() || '';
        preview.innerHTML = '<div class="loading-inline"><span class="spinner"></span> Inspecting target drive/console...</div>';
        try {
            const qs = driveRoot ? `?drive_root=${encodeURIComponent(driveRoot)}` : '';
            const res = await fetch(`/api/dashboard/migration-inspect${qs}`);
            const info = await this._parseJson(res);
            if (!res.ok) throw new Error(info.error || 'Migration inspect failed');

            const pills = [
                `<span class="badge badge-guest">${this.escapeHtml((info.target_type || '').toUpperCase())}: ${this.escapeHtml(info.target_label || '')}</span>`,
                info.booting_360central
                    ? '<span class="status-pill status-completed">Booting 360Central</span>'
                    : (info.booting_aurora
                        ? '<span class="status-pill status-cancelled">Currently Booting Aurora</span>'
                        : '<span class="badge badge-guest">Custom / No launch.ini</span>'),
                info.has_aurora ? '<span class="badge badge-guest">Apps/Aurora Found</span>' : '',
                info.has_launch_backup ? `<span class="status-pill status-completed">Backup: ${this.escapeHtml(info.backup_filename)}</span>` : '',
                `<span class="badge badge-guest">${info.cached_desktop_covers || 0} PC Cover(s) Ready</span>`,
            ].filter(Boolean);

            preview.innerHTML = `
                <div class="list-row-top" style="margin-bottom: 6px; flex-wrap: wrap;">${pills.join('')}</div>
                <div class="subtitle" style="margin-bottom: 6px;"><strong>${this.escapeHtml(info.safety_guarantee || '')}</strong></div>
                <ul style="margin: 4px 0 0 18px; font-size: 0.85rem;">${(info.planned_actions || []).map(a => `<li>${this.escapeHtml(a)}</li>`).join('')}</ul>
            `;
        } catch (err) {
            preview.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
        }
    }

    async replaceAuroraWith360Central() {
        const out = document.getElementById('dashDeployOutput');
        const btn = document.getElementById('dashReplaceAuroraBtn');
        const driveRoot = document.getElementById('drvPath')?.value.trim() || '';
        const customPkg = document.getElementById('dashCustomPkgInput')?.value.trim() || '';

        if (btn) btn.disabled = true;
        if (out) out.innerHTML = '<div class="loading-inline"><span class="spinner"></span> Migrating Aurora -> 360Central (non-destructive; backing up launch.ini)...</div>';

        try {
            const res = await fetch('/api/dashboard/replace-aurora', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({
                    drive_root: driveRoot,
                    package_path: customPkg,
                    sync_covers: false,
                })
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Replace Aurora migration failed');

            const warnHtml = data.warnings && data.warnings.length
                ? `<div class="restricted-notice" style="margin-top: 8px;">${data.warnings.map(w => `<div>${this.escapeHtml(w)}</div>`).join('')}</div>`
                : '';
            if (out) {
                out.innerHTML = `
                    <div class="success-box">
                        <strong>Migrated to 360Central Dashboard!</strong> (<code>${this.escapeHtml(data.new_default_boot || '')}</code>)
                        <ul>${(data.steps || []).map(s => `<li>${this.escapeHtml(s)}</li>`).join('')}</ul>
                        ${warnHtml}
                    </div>
                `;
            }
            this.inspectAuroraMigration();
            this.loadSalviaBridgeStatus();
            this.loadCompanionServerConfig();
        } catch (err) {
            if (out) out.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
        } finally {
            if (btn) btn.disabled = false;
        }
    }

    async restoreAuroraDashboard() {
        const out = document.getElementById('dashDeployOutput');
        const btn = document.getElementById('dashRestoreAuroraBtn');
        const driveRoot = document.getElementById('drvPath')?.value.trim() || '';

        if (btn) btn.disabled = true;
        if (out) out.innerHTML = '<div class="loading-inline"><span class="spinner"></span> Restoring Aurora default boot...</div>';

        try {
            const res = await fetch('/api/dashboard/restore-aurora', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ drive_root: driveRoot })
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Restore Aurora failed');

            if (out) {
                out.innerHTML = `
                    <div class="success-box">
                        <strong>Aurora Dashboard restored!</strong>
                        <ul>${(data.steps || []).map(s => `<li>${this.escapeHtml(s)}</li>`).join('')}</ul>
                    </div>
                `;
            }
            this.inspectAuroraMigration();
        } catch (err) {
            if (out) out.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
        } finally {
            if (btn) btn.disabled = false;
        }
    }

    // ============ PHASE 5: CONSOLE COMPANION SERVER (WINDOWS & MACOS LAN BRIDGE) ============

    async loadCompanionServerConfig() {
        const badge = document.getElementById('companionStatusBadge');
        const box = document.getElementById('companionConfigBox');
        const toggleBtn = document.getElementById('companionToggleBtn');
        const pairedEl = document.getElementById('companionPairedList');
        if (!badge || !box) return;
        try {
            const res = await fetch('/api/companion/server/config');
            const cfg = await this._parseJson(res);
            if (!res.ok) throw new Error(cfg.error || 'Companion config failed');
            this.companionConfig = cfg;
            this._updateBuilderCompanionDot();

            if (cfg.enabled) {
                badge.textContent = `Listening · ${cfg.os || 'PC'}`;
                badge.className = 'dash-toolchain-badge ready';
                if (toggleBtn) toggleBtn.textContent = 'Disable Companion Server';
            } else {
                badge.textContent = 'Disabled';
                badge.className = 'dash-toolchain-badge missing';
                if (toggleBtn) toggleBtn.textContent = 'Enable Companion Server';
            }

            box.innerHTML = `
                <div class="list-row-top" style="margin-bottom: 6px; flex-wrap: wrap;">
                    <span class="badge badge-guest">Host: ${this.escapeHtml(cfg.host_name || 'PC')} (${this.escapeHtml(cfg.os || '')})</span>
                    <span class="status-pill ${cfg.enabled ? 'status-completed' : 'status-cancelled'}">LAN: ${this.escapeHtml(cfg.host_ip || '127.0.0.1')}:${cfg.http_port || 36001}</span>
                    <span class="badge badge-guest">UDP Discovery: ${cfg.udp_port || 36000}</span>
                    <span class="status-pill ${cfg.ai_enabled ? 'status-completed' : 'status-cancelled'}">AI Chat: ${cfg.ai_enabled ? this.escapeHtml(cfg.ai_model || 'Ready') : 'Disabled'}</span>
                </div>
                <div style="margin-top: 6px; font-size: 0.95rem;">
                    Pairing PIN: <strong style="font-size: 1.25rem; letter-spacing: 3px; color: var(--accent);">${this.escapeHtml(cfg.pin || '------')}</strong>
                    <span class="subtitle" style="margin-left: 10px;">Enter this PIN on Xbox 360 &rarr; [Start] &rarr; Audio, Video &amp; PC &rarr; PC Companion Pairing</span>
                </div>
            `;

            if (pairedEl) {
                const list = cfg.paired_consoles || [];
                if (list.length === 0) {
                    pairedEl.innerHTML = '<div class="subtitle">No Xbox 360 consoles paired yet.</div>';
                } else {
                    pairedEl.innerHTML = list.map(c => `
                        <div class="list-row" style="padding: 6px 10px; margin-bottom: 4px; background: var(--bg-elevated); border-radius: 6px; display: flex; justify-content: space-between; align-items: center;">
                            <div>
                                <strong>${this.escapeHtml(c.console_name || 'Xbox 360')}</strong>
                                <span class="subtitle" style="margin-left: 8px;">${this.escapeHtml(c.console_ip || 'LAN')} · FTP /${this.escapeHtml(c.ftp_device || 'Hdd1')}</span>
                            </div>
                            <button type="button" class="btn btn-sm btn-outline" data-unpair-token="${this.escapeHtml(c.token_id || '')}">Unpair</button>
                        </div>
                    `).join('');
                    pairedEl.querySelectorAll('[data-unpair-token]').forEach(b => {
                        b.addEventListener('click', () => this.unpairCompanionConsole(b.dataset.unpairToken));
                    });
                }
            }
        } catch (err) {
            box.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
        }
    }

    async toggleCompanionServer() {
        const out = document.getElementById('companionActionOutput');
        const nextEnabled = !(this.companionConfig && this.companionConfig.enabled);
        try {
            const res = await fetch('/api/companion/server/toggle', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ enabled: nextEnabled })
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Toggle failed');
            await this.loadCompanionServerConfig();
            if (out) out.innerHTML = `<div class="success-box">Console Companion Server ${data.enabled ? 'enabled on LAN' : 'stopped'}.</div>`;
        } catch (err) {
            if (out) out.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
        }
    }

    async regenerateCompanionPin() {
        const out = document.getElementById('companionActionOutput');
        try {
            const res = await fetch('/api/companion/server/toggle', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ action: 'regenerate_pin' })
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'PIN update failed');
            await this.loadCompanionServerConfig();
            if (out) out.innerHTML = `<div class="success-box">Generated new 6-digit pairing PIN: <strong>${this.escapeHtml(data.pin || '')}</strong></div>`;
        } catch (err) {
            if (out) out.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
        }
    }

    async unpairCompanionConsole(tokenId) {
        await fetch('/api/companion/server/toggle', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({ action: 'unpair', token_id: tokenId })
        });
        await this.loadCompanionServerConfig();
    }

    async syncCompanionWishlist() {
        const out = document.getElementById('companionActionOutput');
        if (out) out.innerHTML = '<div class="loading-inline"><span class="spinner"></span> Pulling pending_pc_queue.json from Xbox 360...</div>';
        try {
            const res = await fetch('/api/companion/sync-wishlist', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ pull_from_target: true, auto_start: true })
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Wishlist sync failed');
            if (out) {
                out.innerHTML = data.synced_count > 0
                    ? `<div class="success-box">Queued <strong>${data.synced_count}</strong> wishlist game(s) from Xbox 360 (Batch ${this.escapeHtml(data.batch_id || '')})!</div>`
                    : '<div class="success-box">No pending offline wishlist items found on target drive.</div>';
            }
            if (data.synced_count > 0) {
                if (data.batch_id) this.attachToDownloadTask(data.batch_id);
                await this.loadQueue();
            }
        } catch (err) {
            if (out) out.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
        }
    }

    // ============ XBOX 360 NETWORK AUDIO (BLUETOOTH BRIDGE) & VIDEO STREAM RECEIVER ============

    async loadStreamReceiverStatus() {
        const badge = document.getElementById('streamRxBadge');
        const box = document.getElementById('streamRxStatusBox');
        const vu = document.getElementById('streamAudioVuFill');
        const obsBtn = document.getElementById('streamObsToggleBtn');
        const obsBox = document.getElementById('streamObsBox');
        if (!badge || !box) return;
        try {
            const res = await fetch('/api/stream/status');
            const st = await this._parseJson(res);
            if (!res.ok) throw new Error(st.error || 'Stream status failed');
            this.streamRxState = st;
            this._obsStreamEnabled = Boolean(st.obs_enabled);
            this._updateBuilderCompanionDot();

            if (st.audio_active || st.video_active) {
                badge.textContent = st.audio_active && st.video_active ? 'Audio + Video Live'
                    : (st.audio_active ? 'Audio Live' : 'Video Live');
                badge.className = 'dash-toolchain-badge ready';
            } else if (st.running || this._obsStreamEnabled || this._audioPlayActive || this._videoFeedActive) {
                badge.textContent = this._obsStreamEnabled ? 'OBS Ready' : 'Listening';
                badge.className = 'dash-toolchain-badge ready';
            } else {
                badge.textContent = 'Off';
                badge.className = 'dash-toolchain-badge';
            }

            if (obsBtn) {
                obsBtn.textContent = this._obsStreamEnabled ? 'OBS Studio: ON' : 'OBS Studio: OFF';
                obsBtn.className = this._obsStreamEnabled ? 'btn btn-sm btn-primary' : 'btn btn-sm btn-outline';
            }
            if (obsBox) {
                obsBox.style.display = this._obsStreamEnabled ? 'block' : 'none';
                const urls = st.obs_urls || {};
                const combEl = document.getElementById('obsCombinedUrl');
                const vidEl = document.getElementById('obsVideoUrl');
                const audEl = document.getElementById('obsAudioUrl');
                if (combEl && urls.browser_source) combEl.value = urls.browser_source;
                if (vidEl && urls.video_mjpg) vidEl.value = urls.video_mjpg;
                if (audEl && urls.audio_wav) audEl.value = urls.audio_wav;
            }
            const qSel = document.getElementById('streamVideoQualitySelect');
            if (qSel && typeof st.video_pc_upscale_720p === 'boolean') {
                qSel.value = st.video_pc_upscale_720p ? '720p' : 'native';
            }
            if (vu) {
                const pct = Math.min(100, Math.round((st.audio_level || 0) * 100));
                vu.style.width = `${pct}%`;
            }

            const audioLayout = st.audio_layout || (st.audio_channels === 6 ? '5.1 Surround' : 'Stereo');
            const audioStats = st.audio_reordered ? `, ${st.audio_reordered} reordered` : '';
            const vidDetail = st.video_loading
                ? (st.video_loading_title ? `Loading: ${this.escapeHtml(st.video_loading_title)}...` : 'Loading Game...')
                : (st.video_active
                    ? `${st.video_width}x${st.video_height} @ ${st.video_fps}fps${st.video_pc_encoder ? ` (${this.escapeHtml(st.video_pc_encoder)})` : ''}`
                    : 'Waiting for Xbox');
            const chips = [
                `<span class="badge badge-accent">Your PC IP: ${this.escapeHtml(st.host_ip || '127.0.0.1')}</span>`,
                `<span class="badge ${st.audio_active ? 'badge-accent' : 'badge-guest'}">Audio: ${st.audio_active ? `${this.escapeHtml(audioLayout)} (${st.audio_kbps} kbps${audioStats})` : 'Waiting for Xbox'}</span>`,
                `<span class="badge ${st.video_active ? 'badge-accent' : 'badge-guest'}">Video: ${vidDetail}</span>`,
            ];
            box.innerHTML = `
                <div class="list-row-top" style="gap: 8px; flex-wrap: wrap; margin-bottom: 6px;">${chips.join('')}</div>
                <p class="subtitle">${st.running
                    ? 'Ready! On your Xbox 360, press <strong>[Start] &rarr; Audio, Video &amp; PC &rarr; Audio &amp; Video Streaming</strong>, toggle Audio or Video ON, and press <strong>[X]</strong> to test sound.'
                    : 'Click <strong>Listen to Audio</strong>, <strong>Watch Video</strong>, or <strong>OBS Studio</strong> below to start receiving.'
                }</p>
            `;

            const btIpInput = document.getElementById('btPadXboxIp');
            if (btIpInput && !btIpInput.value.trim() && st.paired_xbox_ip) {
                btIpInput.value = st.paired_xbox_ip;
            }
            if ((st.running || this._audioPlayActive || this._videoFeedActive || this._obsStreamEnabled) && !this._streamStatusTimer) {
                this._streamStatusTimer = setInterval(() => {
                    if (this.activeView === 'stream') this.loadStreamReceiverStatus();
                }, 1000);
            } else if (!st.running && !this._audioPlayActive && !this._videoFeedActive && !this._obsStreamEnabled && this._streamStatusTimer) {
                clearInterval(this._streamStatusTimer);
                this._streamStatusTimer = null;
            }
        } catch (err) {
            badge.textContent = 'Error';
            badge.className = 'dash-toolchain-badge missing';
        }
    }

    async _maybeStopStreamReceiverIfIdle() {
        if (this._audioPlayActive || this._videoFeedActive || this._obsStreamEnabled) return;
        try {
            await fetch('/api/stream/toggle', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ enabled: false }),
            });
            await this.loadStreamReceiverStatus();
        } catch (_) {}
    }

    async autoFindXboxOnLan(sourceMode = 'ftp') {
        const ftpFeedback = document.getElementById('targetFeedback');
        const compOut = document.getElementById('companionActionOutput');
        const btStatus = document.getElementById('btPadStatusText');
        const btn = sourceMode === 'ftp'
            ? document.getElementById('ftpAutoFindBtn')
            : (sourceMode === 'btpad' ? document.getElementById('btPadAutoFindBtn') : document.getElementById('companionAutoFindXboxBtn'));
        const origLabel = btn ? btn.textContent : '';
        if (btn) { btn.disabled = true; btn.textContent = 'Scanning LAN...'; }
        if (sourceMode === 'ftp' && ftpFeedback) ftpFeedback.textContent = 'Scanning your local network for Xbox 360 consoles (FTP 21/2121 & paired devices)...';
        if (sourceMode === 'companion' && compOut) compOut.innerHTML = '<div class="loading-inline"><span class="spinner"></span> Scanning your LAN for Xbox 360 consoles...</div>';
        if (sourceMode === 'btpad' && btStatus) btStatus.textContent = 'Scanning LAN for Xbox 360...';

        try {
            const res = await fetch('/api/target/discover', { method: 'POST' });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Network scan failed');
            const devices = data.devices || [];
            if (devices.length === 0) {
                const msg = `No Xbox 360 found on LAN (${data.scanned_hosts || 0} hosts checked). Make sure Ethernet/Wi-Fi is connected and 360Central/Aurora FTP is running on the console.`;
                if (sourceMode === 'ftp' && ftpFeedback) ftpFeedback.textContent = msg;
                if (sourceMode === 'companion' && compOut) compOut.innerHTML = `<div class="error-inline">${this.escapeHtml(msg)}</div>`;
                if (sourceMode === 'btpad' && btStatus) btStatus.textContent = 'No Xbox 360 found on LAN — check Ethernet/Wi-Fi';
                return;
            }

            const best = devices[0];
            const ftpHostEl = document.getElementById('ftpHost');
            const ftpPortEl = document.getElementById('ftpPort');
            const btIpEl = document.getElementById('btPadXboxIp');
            if (ftpHostEl && (sourceMode === 'ftp' || !ftpHostEl.value.trim() || ftpHostEl.value.trim() === '192.168.1.100')) {
                ftpHostEl.value = best.ip;
            }
            if (ftpPortEl && sourceMode === 'ftp' && best.port) {
                ftpPortEl.value = String(best.port);
            }
            if (btIpEl && (sourceMode === 'btpad' || !btIpEl.value.trim())) {
                btIpEl.value = best.ip;
            }

            if (sourceMode === 'ftp' && ftpFeedback) {
                ftpFeedback.textContent = `Found ${best.label} at ${best.ip}:${best.port}${devices.length > 1 ? ` (+${devices.length - 1} more)` : ''}! Click Connect to link.`;
            }
            if (sourceMode === 'btpad' && btStatus) {
                btStatus.textContent = `Found ${best.label} (${best.ip}) — click Start BT Controller`;
            }
            if (sourceMode === 'companion' && compOut) {
                compOut.innerHTML = `
                    <div class="success-box">
                        Found <strong>${devices.length}</strong> LAN device(s):
                        ${devices.slice(0, 4).map(d => `<span class="badge ${d.is_xbox ? 'badge-accent' : 'badge-guest'}" style="margin-left:6px;">${this.escapeHtml(d.label)}: ${this.escapeHtml(d.ip)}:${d.port}</span>`).join('')}
                    </div>
                `;
            }
        } catch (err) {
            if (sourceMode === 'ftp' && ftpFeedback) ftpFeedback.textContent = `Auto-Find failed: ${err.message}`;
            if (sourceMode === 'companion' && compOut) compOut.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
            if (sourceMode === 'btpad' && btStatus) btStatus.textContent = `Auto-Find error: ${err.message}`;
        } finally {
            if (btn) { btn.disabled = false; btn.textContent = origLabel || 'Auto-Find Xbox'; }
        }
    }

    toggleBtControllerBridge() {
        const btn = document.getElementById('btPadToggleBtn');
        const statusEl = document.getElementById('btPadStatusText');
        const ipEl = document.getElementById('btPadXboxIp');

        if (this._btPadTimer) {
            clearInterval(this._btPadTimer);
            this._btPadTimer = null;
            if (this._btPadPageHide) {
                window.removeEventListener('pagehide', this._btPadPageHide);
                this._btPadPageHide = null;
            }
            const targetIp = (ipEl?.value || '').trim();
            if (targetIp) {
                fetch('/api/stream/controller/input', {
                    method: 'POST',
                    headers: { 'Content-Type': 'application/json' },
                    body: JSON.stringify({ target_ip: targetIp, buttons: 0, lt: 0, rt: 0, lx: 0, ly: 0, active: false }),
                }).catch(() => {});
            }
            if (btn) btn.textContent = 'Start BT Controller';
            if (statusEl) statusEl.textContent = 'Stopped — pair a Bluetooth controller and click Start';
            return;
        }

        const targetIp = (ipEl?.value || '').trim();
        if (!targetIp) {
            if (statusEl) statusEl.textContent = 'Enter your Xbox 360 IP first (e.g. 192.168.1.42)';
            return;
        }
        if (btn) btn.textContent = 'Stop BT Controller';
        if (statusEl) statusEl.textContent = `Listening for Bluetooth pad -> ${targetIp}:36012`;

        this._btPadLastKey = '';
        this._btPadLastSend = 0;
        this._btPadInFlight = false;
        this._btPadPageHide = () => {
            const ip = (document.getElementById('btPadXboxIp')?.value || '').trim();
            if (ip && navigator.sendBeacon) {
                const blob = new Blob([JSON.stringify({ target_ip: ip, buttons: 0, lt: 0, rt: 0, lx: 0, ly: 0, active: false })], { type: 'application/json' });
                navigator.sendBeacon('/api/stream/controller/input', blob);
            }
        };
        window.addEventListener('pagehide', this._btPadPageHide);
        this._btPadTimer = setInterval(() => {
            const pads = navigator.getGamepads ? navigator.getGamepads() : [];
            let gp = null;
            for (let i = 0; i < pads.length; i++) {
                if (pads[i] && pads[i].connected) { gp = pads[i]; break; }
            }
            if (!gp) {
                if (statusEl) statusEl.textContent = `Waiting for Bluetooth controller (press any button)...`;
                return;
            }
            const b = gp.buttons || [];
            const pressed = (idx) => Boolean(b[idx] && b[idx].pressed);
            let mask = 0;
            if (pressed(12)) mask |= 0x0001; // D-Up
            if (pressed(13)) mask |= 0x0002; // D-Down
            if (pressed(14)) mask |= 0x0004; // D-Left
            if (pressed(15)) mask |= 0x0008; // D-Right
            if (pressed(9))  mask |= 0x0010; // Start
            if (pressed(8))  mask |= 0x0020; // Back
            if (pressed(4))  mask |= 0x0100; // LB
            if (pressed(5))  mask |= 0x0200; // RB
            if (pressed(0))  mask |= 0x1000; // A
            if (pressed(1))  mask |= 0x2000; // B
            if (pressed(2))  mask |= 0x4000; // X
            if (pressed(3))  mask |= 0x8000; // Y

            const lt = b[6] ? Math.round((b[6].value || 0) * 255) : 0;
            const rt = b[7] ? Math.round((b[7].value || 0) * 255) : 0;
            const ax0 = (gp.axes && gp.axes.length > 0) ? gp.axes[0] : 0;
            const ax1 = (gp.axes && gp.axes.length > 1) ? gp.axes[1] : 0;
            const lx = Math.abs(ax0) > 0.15 ? Math.round(ax0 * 32767) : 0;
            const ly = Math.abs(ax1) > 0.15 ? Math.round(-ax1 * 32767) : 0;

            const key = `${mask}:${lt}:${rt}:${lx}:${ly}`;
            const now = Date.now();
            const ip = (document.getElementById('btPadXboxIp')?.value || '').trim();
            if (!this._btPadInFlight && ip && ((key !== this._btPadLastKey && (now - this._btPadLastSend) >= 45) || (now - this._btPadLastSend) >= 350)) {
                this._btPadLastKey = key;
                this._btPadLastSend = now;
                this._btPadInFlight = true;
                fetch('/api/stream/controller/input', {
                    method: 'POST',
                    headers: { 'Content-Type': 'application/json' },
                    body: JSON.stringify({ target_ip: ip, buttons: mask, lt, rt, lx, ly, active: true }),
                }).catch(() => {}).finally(() => { this._btPadInFlight = false; });
            }
            if (statusEl) {
                const name = (gp.id || 'Bluetooth Controller').slice(0, 34);
                statusEl.textContent = `Active: ${name} -> ${ip || targetIp}:36012`;
            }
        }, 33);
    }

    async updateStreamPcQuality(upscale720p) {
        const out = document.getElementById('streamRxOutput');
        try {
            const res = await fetch('/api/stream/settings', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ pc_upscale_720p: Boolean(upscale720p) }),
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Failed to update video setting');
            await this.loadStreamReceiverStatus();
            if (out) {
                out.innerHTML = `<div class="success-box">PC Video Output set to <strong>${upscale720p ? 'Crisp 720p HD (PC Upscale &amp; Sharpen)' : 'Native Console Resolution'}</strong>.</div>`;
            }
        } catch (err) {
            if (out) out.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
        }
    }

    async toggleObsStreamSource() {
        const out = document.getElementById('streamRxOutput');
        const nextEnabled = !this._obsStreamEnabled;
        try {
            const res = await fetch('/api/stream/obs/toggle', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({
                    enabled: nextEnabled,
                    stop_receiver_if_idle: !nextEnabled && !this._audioPlayActive && !this._videoFeedActive,
                }),
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'OBS source toggle failed');
            this._obsStreamEnabled = Boolean(data.obs_enabled);
            await this.loadStreamReceiverStatus();
            if (out) {
                out.innerHTML = this._obsStreamEnabled
                    ? `<div class="success-box">OBS Source enabled! Paste <code>${this.escapeHtml(data.obs_urls?.browser_source || '/obs/stream')}</code> into an OBS Browser Source (Video + Audio).</div>`
                    : '<div class="success-box">OBS Source disabled.</div>';
            }
        } catch (err) {
            if (out) out.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
        }
    }

    async toggleWebAudioPlayback() {
        if (this._audioPlayActive || this._audioStarting) {
            this.stopWebAudioPlayback();
            await this._maybeStopStreamReceiverIfIdle();
            return;
        }
        this._audioStarting = true;
        const btn = document.getElementById('streamListenAudioBtn');
        const muteBtn = document.getElementById('streamMuteAudioBtn');
        const out = document.getElementById('streamRxOutput');
        if (btn) btn.disabled = true;
        try {
            if (!this.streamRxState || !this.streamRxState.running) {
                await fetch('/api/stream/toggle', {
                    method: 'POST',
                    headers: { 'Content-Type': 'application/json' },
                    body: JSON.stringify({ enabled: true }),
                });
                await this.loadStreamReceiverStatus();
            }
            if (!this._audioStarting) return;
            try { this._audioCtx?.close(); } catch (_) {}
            const AudioCtx = window.AudioContext || window.webkitAudioContext;
            try {
                this._audioCtx = new AudioCtx({ sampleRate: 48000, latencyHint: 'interactive' });
            } catch (_) {
                // Fallback for Bluetooth headsets / WKWebView enforcing native hardware sample rate
                this._audioCtx = new AudioCtx();
            }
            await this._audioCtx.resume();
            if (!this._audioStarting || !this._audioCtx) return;

            const audioMode = document.getElementById('streamAudioModeSelect')?.value || 'auto';
            let discrete51 = false;
            try {
                const maxCh = this._audioCtx.destination?.maxChannelCount || 2;
                if (maxCh >= 6 && audioMode !== 'stereo') {
                    this._audioCtx.destination.channelCount = 6;
                    this._audioCtx.destination.channelCountMode = 'explicit';
                    this._audioCtx.destination.channelInterpretation = 'discrete';
                    discrete51 = true;
                }
            } catch (_) {
                discrete51 = false;
            }

            this._audioGain = this._audioCtx.createGain();
            const vol = Number(document.getElementById('streamVolumeSlider')?.value ?? 90) / 100;
            this._audioGain.gain.value = this._audioMuted ? 0 : vol;
            this._audioGain.connect(this._audioCtx.destination);

            // Continuous studio AudioWorklet ring buffer (/static/c360_audio_worklet.js) with 4-point Catmull-Rom
            // fractional resampling, 12Hz DC blocker, adaptive jitter buffer & clock-drift PLL.
            const workletCh = discrete51 ? 6 : 2;
            let workletNode = null;
            if (this._audioCtx.audioWorklet && typeof AudioWorkletNode !== 'undefined') {
                try {
                    await this._audioCtx.audioWorklet.addModule('/static/c360_audio_worklet.js?v=' + Date.now());
                    if (!this._audioStarting || !this._audioCtx) return;
                    workletNode = new AudioWorkletNode(this._audioCtx, 'c360-pcm-player', {
                        numberOfInputs: 0,
                        numberOfOutputs: 1,
                        outputChannelCount: [workletCh],
                        processorOptions: { channels: workletCh },
                    });
                    workletNode.connect(this._audioGain);
                    this._audioWorklet = workletNode;
                } catch (_) {
                    workletNode = null;
                }
            }

            this._audioAbort = new AbortController();
            this._audioPlayActive = true;
            this._audioStarting = false;
            if (btn) {
                btn.disabled = false;
                btn.textContent = 'Listen to Audio: ON';
                btn.className = 'btn btn-sm btn-outline';
            }
            if (muteBtn) muteBtn.style.display = 'inline-flex';
            if (out) {
                const modeMsg = discrete51
                    ? 'True 5.1 Surround Sound active (6 discrete channels)'
                    : 'Spatial Virtual Surround + Stereo active (optimized for headphones & speakers)';
                out.innerHTML = `<div class="success-box">Listening for Xbox 360 game &amp; dashboard audio — ${modeMsg}.</div>`;
            }

            const resp = await fetch(`/api/stream/audio.pcm?framed=1&t=${Date.now()}`, { signal: this._audioAbort.signal, cache: 'no-store' });
            if (!resp.ok || !resp.body) throw new Error('Audio stream unavailable');
            const reader = resp.body.getReader();
            let nextPlayTime = this._audioCtx.currentTime + 0.055;
            let carry = new Uint8Array(0);

            while (this._audioPlayActive && this._audioCtx) {
                const { value, done } = await reader.read();
                if (done || !value || !this._audioPlayActive || !this._audioCtx) break;
                const merged = new Uint8Array(carry.length + value.length);
                merged.set(carry, 0);
                merged.set(value, carry.length);
                let off = 0;
                const dv = new DataView(merged.buffer, merged.byteOffset, merged.byteLength);
                const liveMode = document.getElementById('streamAudioModeSelect')?.value || 'auto';

                while (off + 8 <= merged.byteLength) {
                    const sr = Math.max(8000, dv.getUint16(off, true) * 10);
                    const srcCh = dv.getUint16(off + 2, true);
                    const plen = dv.getUint32(off + 4, true);
                    if (plen === 0) {
                        off += 8;
                        continue;
                    }
                    if (plen > 65536) {
                        off = merged.byteLength;
                        break;
                    }
                    if (off + 8 + plen > merged.byteLength) break;

                    const chSafe = srcCh || 2;
                    const frames = Math.floor(plen / (chSafe * 2));
                    if (frames > 0) {
                        const base = off + 8;
                        const use6ch = (chSafe === 6 && discrete51 && liveMode !== 'stereo');
                        const outCh = workletNode ? workletCh : (use6ch ? 6 : 2);
                        const planes = Array.from({ length: outCh }, () => new Float32Array(frames));

                        if (chSafe === 6 && use6ch && outCh === 6) {
                            // Discrete 5.1 Surround Sound (FL, FR, FC, LFE, BL, BR)
                            for (let c = 0; c < 6; c++) {
                                const chData = planes[c];
                                for (let i = 0; i < frames; i++) {
                                    chData[i] = dv.getInt16(base + (i * 6 + c) * 2, true) / 32768.0;
                                }
                            }
                        } else if (chSafe === 6) {
                            // Spatial Virtual Surround downmix with transparent soft-knee limiter (linear <= 0.85)
                            const outL = planes[0];
                            const outR = planes[1];
                            const spatial = (liveMode !== 'stereo');
                            const softClip = (x) => {
                                const ax = x < 0 ? -x : x;
                                if (ax <= 0.85) return x;
                                const y = 0.85 + 0.15 * Math.tanh((ax - 0.85) / 0.15);
                                return x < 0 ? -y : y;
                            };
                            for (let i = 0; i < frames; i++) {
                                const b = base + i * 12;
                                const fl  = dv.getInt16(b,      true) / 32768.0;
                                const fr  = dv.getInt16(b + 2,  true) / 32768.0;
                                const fc  = dv.getInt16(b + 4,  true) / 32768.0;
                                const lfe = dv.getInt16(b + 6,  true) / 32768.0;
                                const bl  = dv.getInt16(b + 8,  true) / 32768.0;
                                const br  = dv.getInt16(b + 10, true) / 32768.0;
                                const center = fc * 0.707 + lfe * 0.35;
                                if (spatial) {
                                    outL[i] = softClip(fl + center + bl * 0.78 - br * 0.14);
                                    outR[i] = softClip(fr + center + br * 0.78 - bl * 0.14);
                                } else {
                                    outL[i] = softClip(fl + center + bl * 0.707);
                                    outR[i] = softClip(fr + center + br * 0.707);
                                }
                            }
                        } else {
                            const outL = planes[0];
                            const outR = planes[1];
                            for (let i = 0; i < frames; i++) {
                                const s0 = dv.getInt16(base + (i * chSafe) * 2, true) / 32768.0;
                                const s1 = chSafe >= 2 ? dv.getInt16(base + (i * chSafe + 1) * 2, true) / 32768.0 : s0;
                                outL[i] = s0;
                                outR[i] = s1;
                            }
                        }

                        if (workletNode) {
                            workletNode.port.postMessage(
                                { planes, sr, frames },
                                planes.map(p => p.buffer)
                            );
                        } else {
                            const audioBuf = this._audioCtx.createBuffer(outCh, frames, sr);
                            for (let c = 0; c < outCh; c++) {
                                audioBuf.copyToChannel(planes[c], c);
                            }
                            const now = this._audioCtx.currentTime;
                            if (nextPlayTime < now + 0.004 || nextPlayTime > now + 0.30) {
                                nextPlayTime = now + 0.055;
                            }
                            const leadErr = nextPlayTime - now - 0.055;
                            const rate = Math.max(0.996, Math.min(1.004, 1.0 + leadErr * 0.15));
                            const src = this._audioCtx.createBufferSource();
                            src.buffer = audioBuf;
                            src.playbackRate.value = rate;
                            src.connect(this._audioGain);
                            src.start(nextPlayTime);
                            nextPlayTime += audioBuf.duration / rate;
                        }
                    }
                    off += 8 + plen;
                }
                carry = merged.slice(off);
            }
        } catch (err) {
            if (err.name !== 'AbortError' && this._audioPlayActive && out) {
                out.innerHTML = `<div class="error-inline">Audio playback stopped: ${this.escapeHtml(err.message)}</div>`;
            }
        } finally {
            this._audioStarting = false;
            if (btn) btn.disabled = false;
            this.stopWebAudioPlayback();
        }
    }

    stopWebAudioPlayback() {
        this._audioStarting = false;
        this._audioPlayActive = false;
        try { this._audioAbort?.abort(); } catch (_) {}
        this._audioAbort = null;
        try { this._audioWorklet?.disconnect(); } catch (_) {}
        this._audioWorklet = null;
        if (this._audioWorkletUrl) {
            try { URL.revokeObjectURL(this._audioWorkletUrl); } catch (_) {}
            this._audioWorkletUrl = null;
        }
        try { this._audioCtx?.close(); } catch (_) {}
        this._audioCtx = null;
        this._audioGain = null;
        const btn = document.getElementById('streamListenAudioBtn');
        const muteBtn = document.getElementById('streamMuteAudioBtn');
        if (btn) {
            btn.textContent = 'Listen to Audio: OFF';
            btn.className = 'btn btn-sm btn-primary';
        }
        if (muteBtn) muteBtn.style.display = 'none';
    }

    toggleWebAudioMute() {
        this._audioMuted = !this._audioMuted;
        const btn = document.getElementById('streamMuteAudioBtn');
        if (btn) btn.textContent = this._audioMuted ? 'Unmute' : 'Mute';
        if (this._audioGain) {
            const vol = Number(document.getElementById('streamVolumeSlider')?.value ?? 90) / 100;
            this._audioGain.gain.value = this._audioMuted ? 0 : vol;
        }
    }

    setWebAudioVolume(val) {
        if (this._audioGain && !this._audioMuted) {
            this._audioGain.gain.value = Math.max(0, Math.min(1, val));
        }
    }

    async toggleStreamVideoFeed() {
        const wrap = document.getElementById('streamVideoWrap');
        const canvas = document.getElementById('streamVideoCanvas');
        const img = document.getElementById('streamVideoImg');
        const btn = document.getElementById('streamToggleVideoBtn');
        const fsBtn = document.getElementById('streamFullscreenVideoBtn');
        const out = document.getElementById('streamRxOutput');
        if (!wrap || (!canvas && !img)) return;
        const visible = Boolean(this._videoFeedActive) || wrap.style.display !== 'none';
        if (visible) {
            this.hideStreamVideoFeed();
            await this._maybeStopStreamReceiverIfIdle();
            if (out) out.innerHTML = '<div class="success-box">Video Stream turned OFF.</div>';
        } else {
            if (!this.streamRxState || !this.streamRxState.running) {
                try {
                    await fetch('/api/stream/toggle', {
                        method: 'POST',
                        headers: { 'Content-Type': 'application/json' },
                        body: JSON.stringify({ enabled: true }),
                    });
                    await this.loadStreamReceiverStatus();
                } catch (_) {}
            }
            this._videoFeedActive = true;
            wrap.style.display = 'block';
            if (btn) {
                btn.textContent = 'Watch Video: ON';
                btn.className = 'btn btn-sm btn-outline';
            }
            if (fsBtn) fsBtn.style.display = 'inline-flex';
            if (out) out.innerHTML = '<div class="success-box">Video preview active — enable Video on your Xbox 360 to see live 30fps HD screen here.</div>';

            if (canvas && typeof createImageBitmap === 'function' && canvas.getContext) {
                canvas.style.display = 'block';
                if (img) img.style.display = 'none';
                this._runDesktopMjpegCanvasLoop(canvas);
            } else if (img) {
                img.style.display = 'block';
                if (canvas) canvas.style.display = 'none';
                img.onerror = () => {
                    if (!this._videoFeedActive) return;
                    clearTimeout(this._videoRetryTimer);
                    this._videoRetryTimer = setTimeout(() => {
                        if (this._videoFeedActive && img) {
                            img.src = `/api/stream/video.mjpg?t=${Date.now()}`;
                        }
                    }, 1500);
                };
                img.src = `/api/stream/video.mjpg?t=${Date.now()}`;
            }
        }
    }

    async _runDesktopMjpegCanvasLoop(canvas) {
        const ctx2d = canvas.getContext('2d', { alpha: false });
        const concatU8 = (a, b) => {
            const out = new Uint8Array(a.length + b.length);
            out.set(a, 0);
            out.set(b, a.length);
            return out;
        };
        const findHeaderEnd = (buf) => {
            for (let i = 0; i + 3 < buf.length; i++) {
                if (buf[i] === 13 && buf[i + 1] === 10 && buf[i + 2] === 13 && buf[i + 3] === 10) return i;
            }
            return -1;
        };
        let pendingBitmap = null;
        let rafScheduled = false;
        const drawFrame = () => {
            rafScheduled = false;
            const bmp = pendingBitmap;
            pendingBitmap = null;
            if (!bmp) return;
            if (this._videoFeedActive && ctx2d) {
                if (canvas.width !== bmp.width || canvas.height !== bmp.height) {
                    canvas.width = bmp.width;
                    canvas.height = bmp.height;
                }
                ctx2d.imageSmoothingEnabled = true;
                ctx2d.imageSmoothingQuality = 'high';
                ctx2d.drawImage(bmp, 0, 0, canvas.width, canvas.height);
            }
            try { bmp.close(); } catch (_) {}
        };

        while (this._videoFeedActive) {
            const ac = new AbortController();
            this._videoAbort = ac;
            let lastRxAt = Date.now();
            const watchdog = setInterval(() => {
                if (!this._videoFeedActive || Date.now() - lastRxAt > 4000) {
                    try { ac.abort(); } catch (_) {}
                }
            }, 1000);
            try {
                const resp = await fetch(`/api/stream/video.mjpg?t=${Date.now()}`, { signal: ac.signal, cache: 'no-store' });
                if (!resp.ok || !resp.body) throw new Error('Video stream unavailable');
                const reader = resp.body.getReader();
                let buf = new Uint8Array(0);
                const dec = new TextDecoder('ascii');
                while (this._videoFeedActive) {
                    const { value, done } = await reader.read();
                    if (done || !value || !this._videoFeedActive) break;
                    lastRxAt = Date.now();
                    buf = concatU8(buf, value);
                    while (this._videoFeedActive) {
                        const hdrEnd = findHeaderEnd(buf);
                        if (hdrEnd < 0) {
                            if (buf.length > 65536) buf = buf.slice(buf.length - 4096);
                            break;
                        }
                        const hdrText = dec.decode(buf.subarray(0, hdrEnd));
                        const mLen = /Content-Length:\s*(\d+)/i.exec(hdrText);
                        if (!mLen) {
                            buf = buf.slice(hdrEnd + 4);
                            continue;
                        }
                        const frameLen = parseInt(mLen[1], 10);
                        if (!frameLen || frameLen > 4194304) {
                            buf = buf.slice(hdrEnd + 4);
                            continue;
                        }
                        const mimeMatch = /Content-Type:\s*([^\r\n;]+)/i.exec(hdrText);
                        const mime = mimeMatch ? mimeMatch[1].trim() : 'image/jpeg';
                        const bodyStart = hdrEnd + 4;
                        const bodyEnd = bodyStart + frameLen;
                        if (buf.length < bodyEnd) break;
                        const frameBytes = buf.slice(bodyStart, bodyEnd);
                        const skipCrLf = (buf[bodyEnd] === 13 && buf[bodyEnd + 1] === 10) ? 2 : 0;
                        buf = buf.slice(bodyEnd + skipCrLf);
                        try {
                            const bmp = await createImageBitmap(new Blob([frameBytes], { type: mime }));
                            if (pendingBitmap) { try { pendingBitmap.close(); } catch (_) {} }
                            pendingBitmap = bmp;
                            if (!rafScheduled) {
                                rafScheduled = true;
                                requestAnimationFrame(drawFrame);
                            }
                        } catch (_) {}
                    }
                }
            } catch (_) {
                if (!this._videoFeedActive) break;
                await new Promise(r => setTimeout(r, 800));
            } finally {
                clearInterval(watchdog);
                if (this._videoAbort === ac) this._videoAbort = null;
            }
        }
        if (pendingBitmap) { try { pendingBitmap.close(); } catch (_) {} pendingBitmap = null; }
    }

    hideStreamVideoFeed() {
        this._videoFeedActive = false;
        try { this._videoAbort?.abort(); } catch (_) {}
        this._videoAbort = null;
        clearTimeout(this._videoRetryTimer);
        this._videoRetryTimer = null;
        const wrap = document.getElementById('streamVideoWrap');
        const canvas = document.getElementById('streamVideoCanvas');
        const img = document.getElementById('streamVideoImg');
        const btn = document.getElementById('streamToggleVideoBtn');
        const fsBtn = document.getElementById('streamFullscreenVideoBtn');
        if (wrap) wrap.style.display = 'none';
        if (canvas) canvas.style.display = 'none';
        if (img) {
            img.onerror = null;
            img.src = '';
            img.removeAttribute('src');
            img.style.display = 'none';
        }
        if (btn) {
            btn.textContent = 'Watch Video: OFF';
            btn.className = 'btn btn-sm btn-primary';
        }
        if (fsBtn) fsBtn.style.display = 'none';
    }

    async cleanSystemUpdates() {
        const out = document.getElementById('ogCompatOutput');
        out.innerHTML = '<div class="loading-inline"><span class="spinner"></span> Cleaning $SystemUpdate folders...</div>';
        try {
            const res = await fetch('/api/drive/clean-system-updates', { method: 'POST' });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Cleanup failed');
            out.innerHTML = data.count > 0
                ? `<div class="success-box">Removed ${data.count} <code>$SystemUpdate</code> folder(s).</div>`
                : '<div class="success-box">No leftover <code>$SystemUpdate</code> folders found.</div>';
        } catch (err) {
            out.innerHTML = `<div class="error-inline">${this.escapeHtml(err.message)}</div>`;
        }
    }

    // ============ HISTORY MODAL ============

    async openHistoryModal() {
        this.openModal('historyModal');
        document.getElementById('historyList').innerHTML = '<div class="loading-box"><span class="spinner"></span></div>';
        await this.loadDownloadHistory(false);
    }

    async loadDownloadHistory(silent = false) {
        try {
            const res = await fetch('/api/download-history');
            if (!res.ok) return;
            const data = await this._parseJson(res);
            this.downloadHistory = data.history || [];

            const badge = document.getElementById('historyCountBadge');
            const total = data.total || 0;
            badge.textContent = total > 99 ? '99+' : String(total);
            badge.style.display = total > 0 ? 'inline-flex' : 'none';

            if (!silent || document.getElementById('historyModal')?.classList.contains('active')) {
                this.renderDownloadHistory();
            }
        } catch (err) {
            console.error(err);
        }
    }

    renderDownloadHistory() {
        const listEl = document.getElementById('historyList');
        const q = (document.getElementById('historyFilterInput')?.value || '').trim().toLowerCase();
        const st = document.getElementById('historyStatusFilter')?.value || 'all';

        const filtered = this.downloadHistory.filter(e => {
            if (st !== 'all' && e.status !== st) return false;
            if (!q) return true;
            return [e.filename, e.saved_name, e.identifier, e.console_name, e.destination].join(' ').toLowerCase().includes(q);
        });

        document.getElementById('clearHistoryBtn').disabled = this.downloadHistory.length === 0;
        document.getElementById('historySummary').textContent = `${filtered.length} / ${this.downloadHistory.length} entries`;

        if (filtered.length === 0) {
            listEl.innerHTML = '<div class="empty-box"><p>No history entries.</p></div>';
            return;
        }

        const labels = { completed: 'Done', error: 'Failed', cancelled: 'Stopped' };
        listEl.innerHTML = filtered.map(e => `
            <div class="list-row-card">
                <div class="list-row-main">
                    <div class="list-row-top">
                        <span class="status-pill status-${this.escapeHtml(e.status)}">${this.escapeHtml(labels[e.status] || e.status)}</span>
                        <span class="history-filename" title="${this.escapeHtml(e.filename)}">${this.escapeHtml(e.saved_name || e.filename)}</span>
                        <span class="file-console">${this.escapeHtml(e.console_name || 'Other')}</span>
                    </div>
                    <div class="history-meta">
                        <span>${this.escapeHtml(this.formatTimestamp(e.timestamp))}</span>
                        ${e.size > 0 ? `<span>${this.formatSize(e.size)}</span>` : ''}
                        ${e.note ? `<span class="success-text">${this.escapeHtml(e.note)}</span>` : ''}
                    </div>
                    ${e.destination ? `<div class="comp-path" title="${this.escapeHtml(e.destination)}">${this.escapeHtml(e.destination)}</div>` : ''}
                    ${e.error ? `<div class="error-text">${this.escapeHtml(e.error)}</div>` : ''}
                </div>
                <div class="btn-row">
                    ${e.identifier && e.filename ? `<button type="button" class="btn btn-sm btn-outline" data-hist-act="redownload" data-id="${this.escapeHtml(e.identifier)}" data-fn="${this.escapeHtml(e.filename)}" data-con="${this.escapeHtml(e.console || 'other')}">Retry</button>` : ''}
                    <button type="button" class="btn btn-sm btn-outline" data-hist-act="delete" data-eid="${this.escapeHtml(e.id)}">&times;</button>
                </div>
            </div>
        `).join('');
    }

    async handleHistoryClick(e) {
        const btn = e.target.closest('[data-hist-act]');
        if (!btn) return;
        const act = btn.dataset.histAct;
        if (act === 'redownload') {
            this.closeModal('historyModal');
            await this.startDownload([{
                identifier: btn.dataset.id,
                filename: btn.dataset.fn,
                console: btn.dataset.con,
                search_console: (btn.dataset.con === 'all' || btn.dataset.con === 'unspecified') ? 'all' : ''
            }]);
        } else if (act === 'delete') {
            await fetch(`/api/download-history/${encodeURIComponent(btn.dataset.eid)}`, { method: 'DELETE' });
            await this.loadDownloadHistory(false);
        }
    }

    async clearDownloadHistory() {
        if (!confirm('Clear all download history? (Files on disk stay untouched.)')) return;
        await fetch('/api/download-history', { method: 'DELETE' });
        await this.loadDownloadHistory(false);
    }

    // ============ PATHS & TARGET MODAL ============

    async openPathsModal() {
        document.getElementById('settingsFilterInput').value = '';
        this.openModal('pathsModal');
        await Promise.all([this.loadPathsAndTarget(), this.loadDetectedDrives()]);
    }

    setTargetMode(mode) {
        this.targetMode = mode;
        document.querySelectorAll('[data-target-mode]').forEach(b => b.classList.toggle('active', b.dataset.targetMode === mode));
        document.getElementById('targetLocalRow').style.display = mode === 'local' ? 'flex' : 'none';
        document.getElementById('targetFtpGrid').style.display = mode === 'ftp' ? 'grid' : 'none';
        const detEl = document.getElementById('targetDetectedVolumes');
        if (detEl && mode !== 'local') detEl.style.display = 'none';
        else if (mode === 'local') this.loadDetectedDrives();
    }

    async loadDetectedDrives() {
        const containers = ['drvDetectedVolumes', 'targetDetectedVolumes']
            .map(id => document.getElementById(id))
            .filter(Boolean);
        if (containers.length === 0) return;
        try {
            const res = await fetch('/api/drives');
            if (!res.ok) return;
            const data = await this._parseJson(res);
            const drives = data.drives || [];
            const html = drives.length === 0 ? '' : (
                '<span class="detected-volumes-label">Detected USB/HDD:</span>' +
                drives.map(d => {
                    const fsTag = d.filesystem && d.filesystem !== 'Unknown' ? ` • ${d.filesystem}` : '';
                    const freeTag = d.free_bytes > 0 ? ` (${this.formatSize(d.free_bytes)} free)` : '';
                    return `<button type="button" class="hint-btn" data-drive-path="${this.escapeHtml(d.path)}" title="${this.escapeHtml(d.path)}">${this.escapeHtml(d.name)}${this.escapeHtml(fsTag)}${this.escapeHtml(freeTag)}</button>`;
                }).join('')
            );
            containers.forEach(el => {
                if (el.id === 'targetDetectedVolumes' && this.targetMode !== 'local') {
                    el.style.display = 'none';
                    return;
                }
                el.innerHTML = html;
                el.style.display = drives.length > 0 ? 'flex' : 'none';
            });
            const drvInp = document.getElementById('drvPath');
            if (drvInp && !drvInp.value.trim() && drives.length > 0) {
                const activeLocal = (this.targetSettings?.local_path || '').trim().toLowerCase();
                const match = activeLocal
                    ? drives.find(d => (d.path || '').trim().toLowerCase() === activeLocal)
                    : null;
                if (match) {
                    drvInp.value = match.path;
                } else if (drives.length === 1) {
                    drvInp.value = drives[0].path;
                }
            }
        } catch (err) {
            console.error('Failed to detect removable drives:', err);
        }
    }

    async loadPathsAndTarget() {
        try {
            const res = await fetch('/api/download-folders');
            if (!res.ok) return;
            const data = await this._parseJson(res);
            this.downloadFolders = data.folders || {};
            this.targetSettings = data.target || {};

            this.setTargetMode(this.targetSettings.target_type || 'local');
            document.getElementById('targetLocalPath').value = this.targetSettings.local_path || '';
            const drvInp = document.getElementById('drvPath');
            if (drvInp && !drvInp.value && data.target_connected && this.targetSettings.local_path) {
                drvInp.value = this.targetSettings.local_path;
            }

            const ftp = this.targetSettings.ftp || {};
            document.getElementById('ftpHost').value = ftp.host || '192.168.1.100';
            document.getElementById('ftpPort').value = ftp.port || 21;
            document.getElementById('ftpUser').value = ftp.username || 'xboxftp';
            document.getElementById('ftpPass').value = ftp.password || 'xboxftp';
            document.getElementById('ftpDevice').value = ftp.device || 'Hdd1';
            document.getElementById('ftpPassive').checked = ftp.passive !== false;

            document.getElementById('optAutoValidate').checked = this.targetSettings.auto_extract_validate !== false;
            const autoSortEnabled = this.targetSettings.auto_sort_all_consoles !== false;
            const optAutoSort = document.getElementById('optAutoSortAll');
            const discAutoSort = document.getElementById('discoverAutoSortToggle');
            if (optAutoSort) optAutoSort.checked = autoSortEnabled;
            if (discAutoSort) discAutoSort.checked = autoSortEnabled;
            document.getElementById('optStripSU').checked = this.targetSettings.txbm?.strip_system_update !== false;
            document.getElementById('optCoverSource').value = this.targetSettings.cover_source || 'xboxunity';

            const chip = document.getElementById('headerTargetChip');
            if (this.targetSettings.target_type === 'ftp') {
                chip.textContent = `FTP: ${ftp.device || 'Hdd1'}`;
                chip.title = `ftp://${ftp.host}:${ftp.port}/${ftp.device}`;
            } else {
                const lp = this.targetSettings.local_path;
                chip.textContent = lp ? `Drive: ${lp.replace(/\\+$/, '').split(/[\\/]/).pop() || lp}` : 'Local Default';
                chip.title = lp || 'Default local downloads folder';
            }

            if (data.capabilities) {
                document.getElementById('capsSummary').textContent =
                    `${data.capabilities.iso2god_cli ? 'GOD: iso2god-rs' : 'GOD: Built-in Python'} • ${data.capabilities.seven_zip ? '7z ready' : '.zip/.gz native'}`;
            }

            this.renderDownloadFolderSettings(this.downloadFolders, document.getElementById('settingsFilterInput')?.value || '');
            this.updateActiveDestIndicator();
        } catch (err) {
            console.error(err);
        }
    }

    collectTargetPayload() {
        return {
            target_type: this.targetMode,
            local_path: document.getElementById('targetLocalPath').value.trim(),
            ftp: {
                host: document.getElementById('ftpHost').value.trim(),
                port: Number(document.getElementById('ftpPort').value) || 21,
                username: document.getElementById('ftpUser').value.trim() || 'xboxftp',
                password: document.getElementById('ftpPass').value,
                device: document.getElementById('ftpDevice').value.trim() || 'Hdd1',
                passive: document.getElementById('ftpPassive').checked,
            },
            txbm: {
                strip_system_update: document.getElementById('optStripSU').checked,
            },
            auto_extract_validate: document.getElementById('optAutoValidate').checked,
            auto_sort_all_consoles: document.getElementById('optAutoSortAll')?.checked !== false,
            cover_source: document.getElementById('optCoverSource').value || 'xboxunity',
        };
    }

    async connectTarget() {
        const fb = document.getElementById('targetFeedback');
        fb.textContent = 'Connecting...';
        fb.className = 'hint-line';
        try {
            const res = await fetch('/api/target/connect', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify(this.collectTargetPayload())
            });
            const data = await this._parseJson(res);
            if (!res.ok || !data.connected) throw new Error(data.error || 'Connection failed');
            fb.textContent = data.target_type === 'ftp'
                ? `Connected via FTP (${data.devices?.join(', ') || 'ready'})`
                : `Connected to ${data.path}`;
            fb.className = 'hint-line success';
            await this.loadPathsAndTarget();
            this.loadLibrary();
            this.loadSalviaBridgeStatus();
            this.loadCompanionServerConfig();
        } catch (err) {
            fb.textContent = err.message;
            fb.className = 'hint-line error';
        }
    }

    async saveTargetOptions() {
        const fb = document.getElementById('targetFeedback');
        try {
            const res = await fetch('/api/target/config', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ ...this.collectTargetPayload(), write_txbm: true })
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Save failed');
            fb.textContent = data.txbm_warning ? `Saved (${data.txbm_warning})` : 'Target options saved!';
            fb.className = 'hint-line success';
            await this.loadPathsAndTarget();
        } catch (err) {
            fb.textContent = err.message;
            fb.className = 'hint-line error';
        }
    }

    async autoMapAllPaths() {
        const driveRoot = document.getElementById('targetLocalPath').value.trim();
        const fb = document.getElementById('targetFeedback');
        const btn = document.getElementById('targetMapAllBtn');
        if (!driveRoot) {
            fb.textContent = 'Select a drive root first.';
            fb.className = 'hint-line error';
            return;
        }
        if (btn) btn.disabled = true;
        fb.textContent = `Creating drive folders & mapping all paths onto ${driveRoot}...`;
        fb.className = 'hint-line';
        try {
            const res = await fetch('/api/paths/map-drive', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ drive_root: driveRoot })
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Auto-map failed');
            if (data.folders) this.downloadFolders = data.folders;
            if (data.target) this.targetSettings = data.target;
            const drvInp = document.getElementById('drvPath');
            if (drvInp && data.target?.local_path) drvInp.value = data.target.local_path;
            const mappedCount = Object.keys(data.folders || {}).length;
            fb.textContent = `Mapped ${mappedCount} folders (Apps/Aurora, Apps/Salvia/roms/*, Games Xbox360, Games Xbox, BadUpdatePayload, Emulators, Homebrew, Downloads & Content) onto ${driveRoot}`;
            fb.className = 'hint-line success';
            await this.loadPathsAndTarget();
            this.loadLibrary();
            this.loadSalviaBridgeStatus();
            this.loadCompanionServerConfig();
        } catch (err) {
            fb.textContent = err.message;
            fb.className = 'hint-line error';
        } finally {
            if (btn) btn.disabled = false;
        }
    }

    renderDownloadFolderSettings(folders, filterText = '') {
        const grid = document.getElementById('settingsGrid');
        if (!grid) return;

        const q = filterText.trim().toLowerCase();
        const specialEntries = [
            { key: 'all', label: 'Downloads (All Consoles / Unspecified Default)', badge: 'Downloads', placeholder: 'e.g. E:\\Downloads', featured: true },
            { key: 'xbox360', label: 'Xbox 360 Games (GOD)', badge: 'Games Xbox360', placeholder: 'e.g. E:\\Games Xbox360' },
            { key: 'xbox360_content', label: 'Xbox 360 DLC / TU / XBLA Content', badge: 'Content/0000000000000000', placeholder: 'e.g. E:\\Content\\0000000000000000' },
            { key: 'xbox_og', label: 'Xbox Original Games', badge: 'Games Xbox', placeholder: 'e.g. E:\\Games Xbox' },
            { key: 'apps', label: 'Apps Folder', badge: 'Apps', placeholder: 'e.g. E:\\Apps' },
            { key: 'aurora', label: 'Aurora Dashboard Folder', badge: 'Apps/Aurora', placeholder: 'e.g. E:\\Apps\\Aurora' },
            { key: 'salvia', label: 'Salvia 360 Folder', badge: 'Apps/Salvia', placeholder: 'e.g. E:\\Apps\\Salvia' },
            { key: 'badupdate', label: 'BadUpdate Payload Folder', badge: 'BadUpdatePayload', placeholder: 'e.g. E:\\BadUpdatePayload' },
            { key: 'emulators', label: 'Standalone Emulators Folder', badge: 'Emulators', placeholder: 'e.g. E:\\Emulators' },
            { key: 'roms_root', label: 'Salvia ROMs Parent Folder', badge: 'Apps/Salvia/roms', placeholder: 'e.g. E:\\Apps\\Salvia\\roms (auto-routes all Salvia cores)' },
            { key: 'homebrew', label: 'Homebrew Folder', badge: 'Homebrew', placeholder: 'e.g. E:\\Homebrew' },
        ];

        let html = '';
        let count = 0;

        for (const s of specialEntries) {
            if (q && !s.label.toLowerCase().includes(q) && !s.key.toLowerCase().includes(q) && !s.badge.toLowerCase().includes(q)) continue;
            count++;
            const val = folders[s.key] || '';
            html += `
                <div class="setting-item ${s.featured ? 'setting-item-featured' : ''}">
                    <label>
                        <span>${this.escapeHtml(s.label)}</span>
                        <span class="badge badge-accent">${this.escapeHtml(s.badge)}</span>
                    </label>
                    <div class="setting-inputs">
                        <input type="text" class="setting-path" value="${this.escapeHtml(val)}" placeholder="${this.escapeHtml(s.placeholder)}" data-console="${s.key}">
                        <button type="button" class="btn btn-sm btn-outline" data-setting-action="save" data-console="${s.key}">Save</button>
                        <button type="button" class="btn btn-sm btn-outline" data-setting-action="browse" data-console="${s.key}">Browse</button>
                        <button type="button" class="btn btn-sm btn-outline" data-setting-action="clear" data-console="${s.key}">Clear</button>
                    </div>
                    <span class="save-feedback" id="feedback-${s.key}"></span>
                </div>
            `;
        }

        for (const [key, cfg] of Object.entries(this.consoleConfig)) {
            if (key === 'xbox360' || key === 'xbox_og') continue;
            if (q && !cfg.name.toLowerCase().includes(q) && !key.toLowerCase().includes(q) && !cfg.folder.toLowerCase().includes(q)) continue;
            count++;
            const val = folders[key] || '';
            html += `
                <div class="setting-item">
                    <label>
                        <span>${this.escapeHtml(cfg.name)}</span>
                        <span class="badge badge-guest">Apps/Salvia/roms/${this.escapeHtml(cfg.folder)}</span>
                    </label>
                    <div class="setting-inputs">
                        <input type="text" class="setting-path" value="${this.escapeHtml(val)}" placeholder="Apps/Salvia/roms/${this.escapeHtml(cfg.folder)}" data-console="${this.escapeHtml(key)}">
                        <button type="button" class="btn btn-sm btn-outline" data-setting-action="save" data-console="${this.escapeHtml(key)}">Save</button>
                        <button type="button" class="btn btn-sm btn-outline" data-setting-action="browse" data-console="${this.escapeHtml(key)}">Browse</button>
                        <button type="button" class="btn btn-sm btn-outline" data-setting-action="clear" data-console="${this.escapeHtml(key)}">Clear</button>
                    </div>
                    <span class="save-feedback" id="feedback-${this.escapeHtml(key)}"></span>
                </div>
            `;
        }

        grid.innerHTML = count > 0 ? html : '<div class="empty-box" style="grid-column: 1 / -1;">No matching paths.</div>';
    }

    async handleSettingsClick(e) {
        const btn = e.target.closest('[data-setting-action]');
        if (!btn) return;
        const { settingAction: action, console: key } = btn.dataset;
        const input = document.querySelector(`.setting-path[data-console="${CSS.escape(key)}"]`);
        if (action === 'save' && input) await this.saveFolder(key, input.value.trim());
        else if (action === 'browse') await this.browseFolderForInput(input, (p) => this.saveFolder(key, p));
        else if (action === 'clear' && input) { input.value = ''; await this.saveFolder(key, ''); }
    }

    async saveFolder(key, folderPath) {
        const fb = document.getElementById(`feedback-${key}`);
        try {
            const res = await fetch(`/api/download-folders/${encodeURIComponent(key)}`, {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ folder: folderPath })
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Failed to save');
            if (data.folder) this.downloadFolders[key] = data.folder;
            else delete this.downloadFolders[key];
            if (fb) {
                fb.textContent = data.folder ? 'Saved' : 'Reset';
                fb.className = 'save-feedback success';
                setTimeout(() => { fb.textContent = ''; }, 2000);
            }
            this.updateActiveDestIndicator();
            this.loadLibrary();
        } catch (err) {
            if (fb) { fb.textContent = err.message; fb.className = 'save-feedback error'; }
        }
    }

    // ============ AI ASSISTANT & AI SETTINGS (OFF BY DEFAULT) ============

    async loadAiSettings() {
        try {
            const res = await fetch('/api/ai/settings');
            if (!res.ok) return;
            const data = await this._parseJson(res);
            if (data.ai) {
                this.aiSettings = data.ai;
                this.applyAiUiState();
            }
        } catch (err) {
            console.error('Failed to load AI settings:', err);
        }
    }

    /** Update AI status badges, nav indicator, and AI Chat setup vs. active view. */
    applyAiUiState() {
        const enabled = Boolean(this.aiSettings && this.aiSettings.enabled);
        const modelName = (this.aiSettings && this.aiSettings.model) || '';
        const ready = enabled && Boolean(modelName);

        const menuPill = document.getElementById('aiMenuStatusPill');
        if (menuPill) {
            menuPill.textContent = enabled ? 'ON' : 'OFF';
            menuPill.classList.toggle('on', enabled);
        }

        const navDot = document.getElementById('aiNavDot');
        if (navDot) {
            navDot.classList.toggle('on', ready);
            navDot.title = ready
                ? `AI Chat ready (${modelName})`
                : (enabled ? 'AI enabled — select a model in AI Settings' : 'AI Assistant is OFF');
        }

        const statusDot = document.getElementById('aiModelStatusDot');
        if (statusDot) {
            statusDot.classList.toggle('off', !ready);
        }

        const libSortBtn = document.getElementById('aiSortLibraryBtn');
        if (libSortBtn) libSortBtn.style.display = enabled ? 'inline-flex' : 'none';

        const modelBadge = document.getElementById('aiActiveModelBadge');
        if (modelBadge) {
            const shortModel = !enabled
                ? 'AI Off'
                : (modelName ? modelName.split('/').pop() : 'Select Model');
            modelBadge.textContent = shortModel;
            modelBadge.title = ready
                ? `Active model: ${modelName} (click to configure)`
                : 'Open AI Settings to enable and select a model';
        }

        const setupCard = document.getElementById('aiChatSetupCard');
        const setupTitle = document.getElementById('aiSetupTitle');
        const setupDesc = document.getElementById('aiSetupDesc');
        const messagesEl = document.getElementById('aiChatMessages');
        const composerEl = document.getElementById('aiChatComposer');
        const clearBtn = document.getElementById('aiClearChatBtn');

        if (setupCard && messagesEl && composerEl) {
            if (!ready) {
                setupCard.style.display = 'flex';
                messagesEl.style.display = 'none';
                composerEl.style.display = 'none';
                if (clearBtn) clearBtn.style.display = 'none';
                if (setupTitle) {
                    setupTitle.textContent = enabled ? 'No AI model selected' : 'AI Assistant is turned off';
                }
                if (setupDesc) {
                    setupDesc.textContent = enabled
                        ? 'Open AI Settings, click "Test & Load Models", pick a model, and save to start chatting.'
                        : 'Connect a local LM Studio, Ollama, or OpenAI-compatible model to chat, ask Xbox 360 & retro questions, and run library tools.';
                }
            } else {
                setupCard.style.display = 'none';
                messagesEl.style.display = 'flex';
                composerEl.style.display = 'block';
                if (clearBtn) {
                    clearBtn.style.display = this.aiChatMessages.length > 0 ? 'inline-flex' : 'none';
                }
            }
        }
    }

    async openAiSettingsModal() {
        await this.loadAiSettings();
        const cfg = this.aiSettings || {};
        this._aiProviderSelection = cfg.provider || 'lmstudio';
        const enEl = document.getElementById('aiEnabledToggle');
        if (enEl) enEl.checked = Boolean(cfg.enabled);
        document.getElementById('aiBaseUrl').value = cfg.base_url || 'http://127.0.0.1:1234/v1';
        document.getElementById('aiApiKey').value = cfg.api_key || '';
        document.getElementById('aiModelInput').value = cfg.model || '';
        document.getElementById('aiTempInput').value = cfg.temperature ?? 0.2;
        document.getElementById('aiMaxStepsInput').value = cfg.max_steps ?? 8;
        document.getElementById('aiAutoSortFallback').checked = cfg.auto_sort_fallback !== false;
        const fb = document.getElementById('aiSettingsFeedback');
        if (fb) { fb.textContent = ''; fb.className = 'hint-line'; }
        this.updateAiModalSummary(Boolean(cfg.enabled));
        this.openModal('aiSettingsModal');
    }

    updateAiModalSummary(enabled) {
        const el = document.getElementById('aiModalSummary');
        if (!el) return;
        const model = document.getElementById('aiModelInput')?.value.trim() || this.aiSettings?.model || '';
        el.textContent = enabled
            ? (model ? `AI ON · ${model}` : 'AI ON · choose or enter a model ID')
            : 'AI is currently OFF';
    }

    applyAiPreset(preset) {
        this._aiProviderSelection = preset;
        const urlEl = document.getElementById('aiBaseUrl');
        const fb = document.getElementById('aiSettingsFeedback');
        if (!urlEl) return;
        if (preset === 'lmstudio') {
            urlEl.value = 'http://127.0.0.1:1234/v1';
            if (fb) { fb.textContent = 'LM Studio Local preset (port 1234). Start the local server in LM Studio.'; fb.className = 'hint-line'; }
        } else if (preset === 'ollama') {
            urlEl.value = 'http://127.0.0.1:11434/v1';
            if (fb) { fb.textContent = 'Ollama Local OpenAI-compatible preset (port 11434).'; fb.className = 'hint-line'; }
        } else {
            urlEl.focus();
            if (fb) { fb.textContent = 'Enter any LAN / Tailscale LM Studio URL (e.g. http://100.x.y.z:1234/v1) or OpenAI-compatible URL.'; fb.className = 'hint-line'; }
        }
    }

    async testAndLoadAiModels() {
        const btn = document.getElementById('aiTestModelsBtn');
        const fb = document.getElementById('aiSettingsFeedback');
        const sel = document.getElementById('aiModelSelect');
        const modelInp = document.getElementById('aiModelInput');
        const baseUrl = document.getElementById('aiBaseUrl').value.trim();
        const apiKey = document.getElementById('aiApiKey').value.trim();

        if (btn) { btn.disabled = true; btn.textContent = 'Connecting...'; }
        if (fb) { fb.textContent = `Querying ${baseUrl || 'http://127.0.0.1:1234/v1'}/models...`; fb.className = 'hint-line'; }

        try {
            const res = await fetch('/api/ai/models', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ base_url: baseUrl, api_key: apiKey })
            });
            const data = await this._parseJson(res);
            if (!res.ok || !data.connected) throw new Error(data.error || 'Could not reach AI server');

            if (data.base_url) document.getElementById('aiBaseUrl').value = data.base_url;
            const models = data.models || [];
            if (sel) {
                sel.innerHTML = models.length > 0
                    ? models.map(m => `<option value="${this.escapeHtml(m)}">${this.escapeHtml(m)}</option>`).join('')
                    : '<option value="">Connected, but no models loaded</option>';
                if (modelInp.value && models.includes(modelInp.value)) {
                    sel.value = modelInp.value;
                } else if (models.length > 0) {
                    sel.value = models[0];
                    if (!modelInp.value.trim()) modelInp.value = models[0];
                }
            }
            if (fb) {
                fb.textContent = models.length > 0
                    ? `Connected · ${models.length} model(s) loaded from ${data.base_url}.`
                    : `Connected to ${data.base_url}, but no models are currently loaded.`;
                fb.className = models.length > 0 ? 'hint-line success' : 'hint-line';
            }
            this.updateAiModalSummary(document.getElementById('aiEnabledToggle')?.checked);
        } catch (err) {
            if (fb) { fb.textContent = `Connection failed: ${err.message}`; fb.className = 'hint-line error'; }
        } finally {
            if (btn) { btn.disabled = false; btn.textContent = 'Test & Load Models'; }
        }
    }

    async saveAiSettings() {
        const fb = document.getElementById('aiSettingsFeedback');
        const payload = {
            enabled: Boolean(document.getElementById('aiEnabledToggle')?.checked),
            provider: this._aiProviderSelection || this.aiSettings?.provider || 'lmstudio',
            base_url: document.getElementById('aiBaseUrl').value.trim(),
            api_key: document.getElementById('aiApiKey').value.trim(),
            model: document.getElementById('aiModelInput').value.trim() || document.getElementById('aiModelSelect')?.value || '',
            temperature: Number(document.getElementById('aiTempInput').value),
            max_steps: Number(document.getElementById('aiMaxStepsInput').value),
            auto_sort_fallback: Boolean(document.getElementById('aiAutoSortFallback')?.checked),
        };
        try {
            const res = await fetch('/api/ai/settings', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify(payload)
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Failed to save AI settings');
            this.aiSettings = data.ai;
            this.applyAiUiState();
            this.updateAiModalSummary(this.aiSettings.enabled);
            if (fb) {
                fb.textContent = this.aiSettings.enabled
                    ? (this.aiSettings.model ? 'Saved · AI Chat is ready.' : 'Saved · Select a model to start chatting.')
                    : 'Saved · AI Assistant is turned off.';
                fb.className = 'hint-line success';
            }
        } catch (err) {
            if (fb) { fb.textContent = err.message; fb.className = 'hint-line error'; }
        }
    }

    /** Sort Downloads & LargeFiles cleanly right inside the Library tab without switching views. */
    async runInlineLibrarySort() {
        const btn = document.getElementById('aiSortLibraryBtn');
        const notice = document.getElementById('libSortNotice');
        if (btn) { btn.disabled = true; btn.textContent = 'Sorting...'; }
        if (notice) {
            notice.style.display = 'flex';
            notice.className = 'inline-status-banner';
            notice.innerHTML = '<span class="spinner"></span><span>Inspecting &amp; sorting Downloads and LargeFiles into your library...</span>';
        }
        try {
            const res = await fetch('/api/unsorted/sort', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({
                    folders: ['downloads', 'large_files'],
                    use_ai_tiebreaker: Boolean(this.aiSettings?.enabled && this.aiSettings?.model),
                })
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'Sort failed');

            const parts = [];
            if (data.sorted_count > 0) parts.push(`Sorted ${data.sorted_count} item(s) into library`);
            if (data.skipped_count > 0) parts.push(`${data.skipped_count} left unsorted`);
            if (data.error_count > 0) parts.push(`${data.error_count} error(s)`);
            const msg = parts.length > 0 ? parts.join(' · ') : 'Downloads and LargeFiles are already empty.';

            if (notice) {
                notice.className = `inline-status-banner ${data.error_count > 0 ? 'warn' : 'success'}`;
                notice.innerHTML = `<span>${this.escapeHtml(msg)}</span><button type="button" class="link-btn" onclick="this.parentElement.style.display='none'">Dismiss</button>`;
            }
            if (data.sorted_count > 0) {
                await this.loadLibrary();
            }
        } catch (err) {
            if (notice) {
                notice.className = 'inline-status-banner error';
                notice.innerHTML = `<span>Sort error: ${this.escapeHtml(err.message)}</span><button type="button" class="link-btn" onclick="this.parentElement.style.display='none'">Dismiss</button>`;
            }
        } finally {
            if (btn) { btn.disabled = false; btn.textContent = 'Sort Unsorted'; }
        }
    }

    autoResizeAiInput() {
        const inp = document.getElementById('aiPromptInput');
        if (!inp) return;
        inp.style.height = 'auto';
        inp.style.height = `${Math.min(inp.scrollHeight, 160)}px`;
    }

    scrollAiChatToBottom(smooth = true) {
        const box = document.getElementById('aiChatMessages');
        if (!box) return;
        box.scrollTo({
            top: box.scrollHeight,
            behavior: smooth ? 'smooth' : 'auto',
        });
    }

    formatAiMarkdown(rawText) {
        const text = String(rawText || '');
        if (!text.trim()) return '';

        const codeBlocks = [];
        let working = text.replace(/```([a-zA-Z0-9_-]*)\n?([\s\S]*?)```/g, (_, lang, code) => {
            const idx = codeBlocks.length;
            codeBlocks.push(`<pre><code>${this.escapeHtml(code.replace(/\n$/, ''))}</code></pre>`);
            return `\u0000CODEBLOCK_${idx}\u0000`;
        });

        const renderInline = (str) => {
            let out = this.escapeHtml(str);
            out = out.replace(/`([^`\n]+)`/g, '<code>$1</code>');
            out = out.replace(/\*\*([^*]+)\*\*/g, '<strong>$1</strong>');
            out = out.replace(/(^|[^*])\*([^*\n]+)\*/g, '$1<em>$2</em>');
            return out;
        };

        const lines = working.split(/\r?\n/);
        const htmlParts = [];
        let i = 0;

        while (i < lines.length) {
            const line = lines[i];
            const trimmed = line.trim();

            if (!trimmed) {
                i++;
                continue;
            }

            const cbMatch = trimmed.match(/^\u0000CODEBLOCK_(\d+)\u0000$/);
            if (cbMatch) {
                htmlParts.push(codeBlocks[Number(cbMatch[1])]);
                i++;
                continue;
            }

            const headingMatch = trimmed.match(/^(#{1,4})\s+(.+)$/);
            if (headingMatch) {
                const tag = headingMatch[1].length <= 2 ? 'h3' : 'h4';
                htmlParts.push(`<${tag}>${renderInline(headingMatch[2])}</${tag}>`);
                i++;
                continue;
            }

            if (trimmed.startsWith('> ')) {
                const quoteLines = [];
                while (i < lines.length && lines[i].trim().startsWith('> ')) {
                    quoteLines.push(renderInline(lines[i].trim().slice(2)));
                    i++;
                }
                htmlParts.push(`<blockquote>${quoteLines.join('<br>')}</blockquote>`);
                continue;
            }

            if (/^[-*•]\s+/.test(trimmed)) {
                const items = [];
                while (i < lines.length && /^[-*•]\s+/.test(lines[i].trim())) {
                    items.push(`<li>${renderInline(lines[i].trim().replace(/^[-*•]\s+/, ''))}</li>`);
                    i++;
                }
                htmlParts.push(`<ul>${items.join('')}</ul>`);
                continue;
            }

            if (/^\d+\.\s+/.test(trimmed)) {
                const items = [];
                while (i < lines.length && /^\d+\.\s+/.test(lines[i].trim())) {
                    items.push(`<li>${renderInline(lines[i].trim().replace(/^\d+\.\s+/, ''))}</li>`);
                    i++;
                }
                htmlParts.push(`<ol>${items.join('')}</ol>`);
                continue;
            }

            const paraLines = [];
            while (
                i < lines.length
                && lines[i].trim()
                && !/^\u0000CODEBLOCK_(\d+)\u0000$/.test(lines[i].trim())
                && !/^(#{1,4})\s+/.test(lines[i].trim())
                && !lines[i].trim().startsWith('> ')
                && !/^[-*•]\s+/.test(lines[i].trim())
                && !/^\d+\.\s+/.test(lines[i].trim())
            ) {
                paraLines.push(renderInline(lines[i]));
                i++;
            }
            if (paraLines.length > 0) {
                htmlParts.push(`<p>${paraLines.join('<br>')}</p>`);
            }
        }

        let rendered = htmlParts.join('');
        rendered = rendered.replace(/\u0000CODEBLOCK_(\d+)\u0000/g, (_, idx) => codeBlocks[Number(idx)] || '');
        return rendered;
    }

    _buildAiThinkingHtml(reasoning, isRunning, hasReply) {
        if (!reasoning || !reasoning.trim()) return '';
        const activelyThinking = isRunning && !hasReply;
        const label = activelyThinking ? 'Thinking...' : 'Thought process';
        return `
            <details class="ai-thinking-details${activelyThinking ? ' is-live' : ''}"${activelyThinking ? ' open' : ''}>
                <summary>
                    <span class="ai-thinking-dot"></span>
                    <span>${label}</span>
                </summary>
                <div class="ai-thinking-body">${this.escapeHtml(reasoning)}</div>
            </details>
        `;
    }

    _buildAiStepsHtml(steps, openByDefault = false) {
        if (!steps || steps.length === 0) return '';
        const count = steps.length;
        const rows = steps.map(s => {
            const ms = Number(s.elapsed_ms);
            const timeLabel = ms > 0 ? (ms >= 1000 ? `${(ms / 1000).toFixed(1)}s` : `${ms}ms`) : '';
            return `
                <div class="ai-step-row ${s.ok ? '' : 'err'}">
                    <span class="step-dot"></span>
                    <span><strong>${this.escapeHtml(s.tool)}</strong> — ${this.escapeHtml(s.summary)}</span>
                    ${timeLabel ? `<span class="ai-step-time">${timeLabel}</span>` : ''}
                </div>
            `;
        }).join('');
        return `
            <details class="ai-steps-details"${openByDefault ? ' open' : ''}>
                <summary>Used ${count} tool${count === 1 ? '' : 's'}</summary>
                <div class="ai-steps-list">${rows}</div>
            </details>
        `;
    }

    _renderAiMessageElement(msg) {
        const timeStr = msg.timestamp
            ? new Date(msg.timestamp).toLocaleTimeString(undefined, { hour: '2-digit', minute: '2-digit' })
            : '';

        if (msg.role === 'user') {
            return `
                <div class="ai-msg ai-msg-user" data-msg-id="${this.escapeHtml(msg.id)}">
                    <div class="ai-msg-bubble">${this.escapeHtml(msg.content)}</div>
                    ${timeStr ? `<span class="ai-msg-meta">${this.escapeHtml(timeStr)}</span>` : ''}
                </div>
            `;
        }

        const isRunning = msg.status === 'running' || msg.status === 'cancelling';
        const hasReply = Boolean(msg.content && msg.content.trim());
        const showStage = isRunning && !hasReply;
        const stageHtml = showStage
            ? `<div class="ai-stage-bar"><span class="spinner"></span><span>${this.escapeHtml(msg.stage || 'Thinking...')}</span></div>`
            : '';
        const thinkingHtml = this._buildAiThinkingHtml(msg.reasoning, isRunning, hasReply);
        const stepsHtml = this._buildAiStepsHtml(msg.steps, isRunning);

        let bodyHtml = '';
        if (msg.status === 'error') {
            bodyHtml = `<div class="ai-reply-content"><span class="error-text">${this.escapeHtml(msg.error || 'Unknown AI error')}</span></div>`;
        } else if (hasReply) {
            bodyHtml = `<div class="ai-reply-content${isRunning ? ' is-streaming' : ''}">${this.formatAiMarkdown(msg.content)}</div>`;
        }

        const actionPills = [];
        if (msg.download_task_ids && msg.download_task_ids.length > 0) {
            actionPills.push(`<button type="button" class="ai-msg-action-pill" data-goto-view="queue">View Download Queue &rarr;</button>`);
        }
        if (msg.library_changed || (msg.sorted_count && msg.sorted_count > 0)) {
            actionPills.push(`<button type="button" class="ai-msg-action-pill success" data-goto-view="library">Open Library &rarr;</button>`);
        }
        const actionsHtml = actionPills.length > 0 ? `<div class="ai-msg-actions">${actionPills.join('')}</div>` : '';

        return `
            <div class="ai-msg ai-msg-assistant" data-msg-id="${this.escapeHtml(msg.id)}">
                <div class="ai-msg-avatar" aria-hidden="true">
                    <svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2">
                        <path d="M12 3l1.9 5.1L19 10l-5.1 1.9L12 17l-1.9-5.1L5 10l5.1-1.9L12 3z"/>
                    </svg>
                </div>
                <div class="ai-msg-assistant-wrap">
                    <div class="ai-msg-bubble">
                        ${stageHtml}
                        ${thinkingHtml}
                        ${stepsHtml}
                        ${bodyHtml}
                        ${actionsHtml}
                    </div>
                    ${timeStr && !isRunning ? `<span class="ai-msg-meta">${this.escapeHtml(timeStr)}</span>` : ''}
                </div>
            </div>
        `;
    }

    renderAiChatMessages(scroll = true) {
        const container = document.getElementById('aiChatMessages');
        const clearBtn = document.getElementById('aiClearChatBtn');
        if (!container) return;

        const hasMessages = this.aiChatMessages.length > 0;
        if (clearBtn) {
            const ready = Boolean(this.aiSettings?.enabled && this.aiSettings?.model);
            clearBtn.style.display = (ready && hasMessages) ? 'inline-flex' : 'none';
        }

        let welcomeEl = document.getElementById('aiChatWelcome');
        container.querySelectorAll('.ai-msg').forEach(el => el.remove());

        if (!hasMessages) {
            if (welcomeEl) welcomeEl.style.display = 'flex';
            return;
        }

        if (welcomeEl) welcomeEl.style.display = 'none';
        const html = this.aiChatMessages.map(m => this._renderAiMessageElement(m)).join('');
        container.insertAdjacentHTML('beforeend', html);

        if (scroll) this.scrollAiChatToBottom(true);
    }

    _updateAiMessageInDom(msg) {
        const container = document.getElementById('aiChatMessages');
        if (!container) return;
        const existing = container.querySelector(`.ai-msg[data-msg-id="${msg.id}"]`);
        const wasNearBottom = (container.scrollHeight - container.scrollTop - container.clientHeight) < 140;
        const prevStepsOpen = existing?.querySelector('.ai-steps-details')?.open;
        const prevThinkDet = existing?.querySelector('.ai-thinking-details');
        const prevThinkOpen = prevThinkDet ? prevThinkDet.open : undefined;
        const wasActivelyThinking = prevThinkDet ? prevThinkDet.classList.contains('is-live') : false;

        const temp = document.createElement('div');
        temp.innerHTML = this._renderAiMessageElement(msg).trim();
        const nextEl = temp.firstElementChild;
        const isRunning = msg.status === 'running' || msg.status === 'cancelling';

        if (nextEl) {
            const nextSteps = nextEl.querySelector('.ai-steps-details');
            if (nextSteps && prevStepsOpen !== undefined && isRunning) {
                nextSteps.open = prevStepsOpen;
            }
            const nextThink = nextEl.querySelector('.ai-thinking-details');
            if (nextThink) {
                const nowActivelyThinking = nextThink.classList.contains('is-live');
                // Keep user's toggle state while actively thinking; auto-collapse when transitioning into final answer
                if (prevThinkOpen !== undefined && nowActivelyThinking === wasActivelyThinking && isRunning) {
                    nextThink.open = prevThinkOpen;
                }
                if (nowActivelyThinking && nextThink.open) {
                    const body = nextThink.querySelector('.ai-thinking-body');
                    if (body) setTimeout(() => { body.scrollTop = body.scrollHeight; }, 0);
                }
            }
        }

        if (existing && nextEl) {
            existing.replaceWith(nextEl);
        } else if (nextEl) {
            container.appendChild(nextEl);
        }

        if (wasNearBottom) this.scrollAiChatToBottom(false);
    }

    _stopAiListeners() {
        if (this.aiEventSource) {
            try { this.aiEventSource.close(); } catch (_) {}
            this.aiEventSource = null;
        }
        if (this.aiPollTimer) {
            clearInterval(this.aiPollTimer);
            this.aiPollTimer = null;
        }
    }

    async clearAiChat() {
        if (this.aiRunId) {
            await this.cancelAiRun();
        }
        this._stopAiListeners();
        this.aiRunId = null;
        this._activeAiMsgId = null;
        this.aiChatHistory = [];
        this.aiChatMessages = [];
        const runBtn = document.getElementById('aiRunBtn');
        const cancelBtn = document.getElementById('aiCancelBtn');
        const statusEl = document.getElementById('aiComposerStatus');
        if (runBtn) runBtn.disabled = false;
        if (cancelBtn) cancelBtn.style.display = 'none';
        if (statusEl) statusEl.textContent = '';
        this.renderAiChatMessages(false);
        document.getElementById('aiPromptInput')?.focus();
    }

    async runAiPrompt(overridePrompt = null) {
        if (!this.aiSettings?.enabled) {
            this.openAiSettingsModal();
            return;
        }
        if (!this.aiSettings?.model) {
            this.showNoticePopup('No AI Model Configured', ['Open Profile → AI Settings, click "Test & Load Models", select a model, and save.']);
            this.openAiSettingsModal();
            return;
        }

        const inp = document.getElementById('aiPromptInput');
        const prompt = (overridePrompt !== null ? overridePrompt : (inp?.value || '')).trim();
        if (!prompt) return;

        if (this.activeView !== 'ai') this.switchView('ai');

        if (this.aiRunId || this.aiEventSource || this.aiPollTimer) {
            await this.cancelAiRun();
            this._stopAiListeners();
        }

        if (inp) {
            inp.value = '';
            this.autoResizeAiInput();
        }

        const nowIso = new Date().toISOString();
        const userMsg = {
            id: `u_${Date.now()}_${Math.random().toString(36).slice(2, 6)}`,
            role: 'user',
            content: prompt,
            timestamp: nowIso,
        };
        const assistantMsg = {
            id: `a_${Date.now()}_${Math.random().toString(36).slice(2, 6)}`,
            role: 'assistant',
            content: '',
            reasoning: '',
            status: 'running',
            stage: 'Connecting to AI model...',
            steps: [],
            error: '',
            download_task_ids: [],
            sorted_count: 0,
            library_changed: false,
            timestamp: nowIso,
        };

        this.aiChatMessages.push(userMsg, assistantMsg);
        this._activeAiMsgId = assistantMsg.id;
        this.renderAiChatMessages(true);

        const runBtn = document.getElementById('aiRunBtn');
        const cancelBtn = document.getElementById('aiCancelBtn');
        const statusEl = document.getElementById('aiComposerStatus');
        if (runBtn) runBtn.disabled = true;
        if (cancelBtn) {
            cancelBtn.style.display = 'inline-flex';
            cancelBtn.disabled = false;
        }
        if (statusEl) statusEl.textContent = 'Streaming...';

        try {
            const res = await fetch('/api/ai/run', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ prompt, history: this.aiChatHistory })
            });
            const data = await this._parseJson(res);
            if (!res.ok) throw new Error(data.error || 'AI request failed');
            this.aiRunId = data.run_id;
            this._lastAiPrompt = prompt;
            this.streamAiRun();
        } catch (err) {
            assistantMsg.status = 'error';
            assistantMsg.error = err.message;
            assistantMsg.timestamp = new Date().toISOString();
            this._updateAiMessageInDom(assistantMsg);
            if (runBtn) runBtn.disabled = false;
            if (cancelBtn) cancelBtn.style.display = 'none';
            if (statusEl) statusEl.textContent = '';
        }
    }

    async cancelAiRun() {
        if (!this.aiRunId) return;
        const btn = document.getElementById('aiCancelBtn');
        if (btn) btn.disabled = true;
        try {
            await fetch(`/api/ai/cancel/${encodeURIComponent(this.aiRunId)}`, { method: 'POST' });
        } catch (_) {}
    }

    _applyAiRunSnapshot(targetMsgId, data) {
        const msg = this.aiChatMessages.find(m => m.id === targetMsgId);
        if (!msg) {
            this._stopAiListeners();
            return true;
        }

        msg.steps = Array.isArray(data.steps) ? data.steps : [];
        msg.stage = data.stage || 'Working...';
        msg.status = data.status;
        if (typeof data.reasoning === 'string') msg.reasoning = data.reasoning;
        if (typeof data.reply === 'string') msg.content = data.reply;

        const statusEl = document.getElementById('aiComposerStatus');
        if (data.status === 'running' || data.status === 'cancelling') {
            if (statusEl) statusEl.textContent = msg.content ? 'Streaming reply...' : (msg.stage || 'Working...');
            this._updateAiMessageInDom(msg);
            return false;
        }

        this._stopAiListeners();
        this.aiRunId = null;

        const runBtn = document.getElementById('aiRunBtn');
        const cancelBtn = document.getElementById('aiCancelBtn');
        if (runBtn) runBtn.disabled = false;
        if (cancelBtn) cancelBtn.style.display = 'none';
        if (statusEl) statusEl.textContent = '';

        msg.timestamp = new Date().toISOString();
        msg.download_task_ids = Array.isArray(data.download_task_ids) ? data.download_task_ids : [];
        msg.sorted_count = data.sorted_count || 0;
        msg.library_changed = Boolean(data.library_changed);

        if (data.status === 'error') {
            msg.error = data.error || 'Unknown AI error';
            this._updateAiMessageInDom(msg);
            return true;
        }

        const replyText = data.reply || 'Done.';
        msg.content = replyText;
        this._updateAiMessageInDom(msg);

        if (data.status === 'completed' && this._lastAiPrompt) {
            this.aiChatHistory.push({ role: 'user', content: this._lastAiPrompt });
            this.aiChatHistory.push({ role: 'assistant', content: replyText });
            if (this.aiChatHistory.length > 24) this.aiChatHistory = this.aiChatHistory.slice(-24);
        }

        if (msg.download_task_ids.length > 0) {
            this.loadQueue();
            this.attachToDownloadTask(msg.download_task_ids[msg.download_task_ids.length - 1]);
        }
        if (msg.library_changed || msg.sorted_count > 0) {
            this.loadLibrary();
        }
        return true;
    }

    streamAiRun() {
        if (!this.aiRunId) return;
        this._stopAiListeners();

        if (typeof EventSource === 'undefined') {
            this.pollAiRun();
            return;
        }

        const runId = this.aiRunId;
        const targetMsgId = this._activeAiMsgId;
        const es = new EventSource(`/api/ai/stream/${encodeURIComponent(runId)}`);
        this.aiEventSource = es;

        es.onmessage = (evt) => {
            if (!evt.data) return;
            try {
                const data = JSON.parse(evt.data);
                const done = this._applyAiRunSnapshot(targetMsgId, data);
                if (done) {
                    try { es.close(); } catch (_) {}
                }
            } catch (err) {
                console.error('AI stream parse error:', err);
            }
        };

        es.onerror = () => {
            try { es.close(); } catch (_) {}
            if (this.aiEventSource === es) this.aiEventSource = null;
            // Seamlessly fall back to polling if the run is still active
            if (this.aiRunId === runId && !this.aiPollTimer) {
                this.pollAiRun();
            }
        };
    }

    pollAiRun() {
        if (!this.aiRunId) return;
        const targetMsgId = this._activeAiMsgId;
        let errCount = 0;
        let inFlight = false;
        const poll = async () => {
            if (inFlight) return;
            inFlight = true;
            try {
                if (!this.aiRunId) {
                    this._stopAiListeners();
                    return;
                }
                const res = await fetch(`/api/ai/status/${encodeURIComponent(this.aiRunId)}`);
                if (!res.ok) {
                    this._stopAiListeners();
                    this.aiRunId = null;
                    const runBtn = document.getElementById('aiRunBtn');
                    const cancelBtn = document.getElementById('aiCancelBtn');
                    const statusEl = document.getElementById('aiComposerStatus');
                    if (runBtn) runBtn.disabled = false;
                    if (cancelBtn) cancelBtn.style.display = 'none';
                    if (statusEl) statusEl.textContent = '';
                    const lostMsg = this.aiChatMessages.find(m => m.id === targetMsgId);
                    if (lostMsg && (lostMsg.status === 'running' || lostMsg.status === 'cancelling')) {
                        lostMsg.status = 'error';
                        lostMsg.error = 'Lost connection to AI run.';
                        this._updateAiMessageInDom(lostMsg);
                    }
                    return;
                }
                errCount = 0;
                const data = await this._parseJson(res);
                this._applyAiRunSnapshot(targetMsgId, data);
            } catch (err) {
                console.error('AI status poll error:', err);
                errCount += 1;
                if (errCount >= 5) {
                    this._stopAiListeners();
                    this.aiRunId = null;
                    const runBtn = document.getElementById('aiRunBtn');
                    const cancelBtn = document.getElementById('aiCancelBtn');
                    const statusEl = document.getElementById('aiComposerStatus');
                    if (runBtn) runBtn.disabled = false;
                    if (cancelBtn) cancelBtn.style.display = 'none';
                    if (statusEl) statusEl.textContent = '';
                    const lostMsg = this.aiChatMessages.find(m => m.id === targetMsgId);
                    if (lostMsg && (lostMsg.status === 'running' || lostMsg.status === 'cancelling')) {
                        lostMsg.status = 'error';
                        lostMsg.error = 'Lost connection to AI run.';
                        this._updateAiMessageInDom(lostMsg);
                    }
                }
            } finally {
                inFlight = false;
            }
        };
        poll();
        this.aiPollTimer = setInterval(poll, 700);
    }

    // ============ PICKERS & UTILS ============

    async browseFolderForInput(inputEl, onPicked = null, opts = {}) {
        try {
            const res = await fetch('/api/browse-folder', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({
                    initial_dir: inputEl?.value.trim() || '',
                    prefer_volumes: Boolean(opts && opts.prefer_volumes)
                })
            });
            const data = await this._parseJson(res);
            if (!data.supported) {
                this.showNoticePopup('Folder Picker Unavailable', [data.error || 'Paste the folder path directly.']);
                inputEl?.focus();
                return '';
            }
            if (data.folder && inputEl) {
                inputEl.value = data.folder;
                if (onPicked) await onPicked(data.folder);
            }
            return data.folder || '';
        } catch (err) {
            inputEl?.focus();
            return '';
        }
    }

    async pickFilesRaw(mode) {
        try {
            const res = await fetch('/api/browse-files', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ mode })
            });
            const data = await this._parseJson(res);
            if (!data.supported) {
                this.showNoticePopup('File Picker Unavailable', [data.error || 'Paste the path manually.']);
                return [];
            }
            return data.paths || [];
        } catch (err) {
            return [];
        }
    }

    formatSize(bytes) {
        const num = Number(bytes) || 0;
        if (num <= 0) return '0 B';
        const k = 1024;
        const sizes = ['B', 'KB', 'MB', 'GB', 'TB'];
        const i = Math.min(sizes.length - 1, Math.floor(Math.log(num) / Math.log(k)));
        return `${parseFloat((num / Math.pow(k, i)).toFixed(1))} ${sizes[i]}`;
    }

    formatTimestamp(isoStr) {
        if (!isoStr) return '';
        const dt = new Date(isoStr);
        if (Number.isNaN(dt.getTime())) return isoStr;
        return dt.toLocaleString(undefined, { month: 'short', day: 'numeric', hour: '2-digit', minute: '2-digit' });
    }

    escapeHtml(text) {
        if (text === null || text === undefined) return '';
        return String(text)
            .replace(/&/g, '&amp;')
            .replace(/</g, '&lt;')
            .replace(/>/g, '&gt;')
            .replace(/"/g, '&quot;')
            .replace(/'/g, '&#39;');
    }
}

const app = new Central360();
