(() => {
    'use strict';

    const $ = id => document.getElementById(id);
    const pages = {
        overview: ['概览', 'OVERVIEW', '用量、余额与最新动态，一目了然。'],
        wallet: ['钱包', 'WALLET', '查看余额、兑换卡密，随时为账户补充额度。'],
        credentials: ['API Key', 'API KEY', '每个 API Key 可独立选择渠道、设置消费限额。'],
        models: ['模型广场', 'MODELS', '浏览模型价格与服务表现，选择合适的 Provider。'],
        history: ['历史记录', 'REQUEST HISTORY', '回顾每一次 API 调用，了解用量与响应表现。'],
        invoice: ['发票管理', 'INVOICES', '申请电子发票，查看开票记录。']
    };
    const state = {
        page: '', modelIndex: 0, account: null, models: null, accountStatus: 'loading', modelStatus: 'loading',
        accountError: '', modelError: '', modelType: 'text', pending: 0, saving: false,
        accountRequest: 0, modelRequest: 0, stabilityRequest: 0, userRequest: 0, loggingOut: false,
        logRequest: 0, logStart: -1, logLimit: 100, logs: [], logLoaded: false, logLoading: false, logError: ''
    };
    const numberFormat = new Intl.NumberFormat('zh-CN');
    const overviewUsage = {request: 0, status: 'idle', rows: [], error: '', period: 'all', day: 0};
    function accountKeys() { return Array.isArray(state.account?.keys) ? state.account.keys : []; }
    function findAccountKey(key) { return accountKeys().find(item => item.key === key); }
    function validAccountData(data) {
        return !!data && typeof data === 'object' && !Array.isArray(data) && Array.isArray(data.keys)
            && data.keys.every(item => typeof item?.key === 'string' && item.key.startsWith('sk-'));
    }
    function normalizeAccountData(data) {
        if (!data || typeof data !== 'object' || Array.isArray(data) || Array.isArray(data.keys)) return data;
        const map = data.key && typeof data.key === 'object' && !Array.isArray(data.key) ? data.key : {};
        return {...data, keys: Object.entries(map).map(([key, raw]) => {
            const info = raw && typeof raw === 'object' && !Array.isArray(raw) ? raw : {};
            const providers = info.provider && typeof info.provider === 'object' && !Array.isArray(info.provider) ? info.provider : {};
            return {
                key,
                name: typeof info.name === 'string' ? info.name : '',
                providers,
                limit: numeric(info.limit),
                usage: {
                    all: {tokens: numeric(info.token_all), useage: numeric(info.useage_all), calls: numeric(info.calls_all)},
                    today: {tokens: numeric(info.token_today), useage: numeric(info.useage_today), calls: numeric(info.calls_today)}
                }
            };
        })};
    }
    const keyUsagePeriod = {};
    const keyUsageOpen = {};
    const wallet = {submitting: false};
    const invoice = {available: 0, request: 0, prefilled: false, submitting: false};
    const CARD_CODE_PATTERN = /^[A-Za-z0-9]{40}$/;
    const usageColors = ['#f97316', '#5b8def', '#36a58b', '#a78bda', '#e7b34f', '#dc8194', '#56b5ce', '#8c94a4'];
    const usageCompactNumber = new Intl.NumberFormat('zh-CN', {notation: 'compact', maximumFractionDigits: 2});
    const CNY_PER_MILLION_CREDITS = 0.3;
    const moneyFormat = new Intl.NumberFormat('zh-CN', {minimumFractionDigits: 2, maximumFractionDigits: 7});
    const balanceFormat = new Intl.NumberFormat('zh-CN', {minimumFractionDigits: 2, maximumFractionDigits: 2});
    const STABILITY_BUCKETS = 3 * 24 * 4;
    const STABILITY_BUCKET_MS = 15 * 60 * 1000;
    const NOTICE_READ_KEY = 'neuq.token.readNotices';
    let noticeSnapshot = '[]', readNotices = null;
    try { readNotices = localStorage.getItem(NOTICE_READ_KEY); } catch (_) {}
    let toastTimer;
    let searchTimer;
    let tokenTooltipTimer;
    let tokenTooltipTarget;
    let modelLogTooltipTimer;
    let modelLogTooltipTarget;
    let pricePopoverTimer;
    let pricePopoverTarget;
    let pricePopoverPinned = false;
    let providerPickerSelect;
    let providerPickerIndex = -1;
    let providerSearch = '';
    let providerSearchTime = 0;
    const priceFormats = new Set(['per', 'token', 'normal', 'deepseek', 'lengthdouble', 'openrouter']);
    const officialPriceFormat = new Intl.NumberFormat('zh-CN', {maximumFractionDigits: 10});
    const summaryPriceFormat = new Intl.NumberFormat('zh-CN', {maximumSignificantDigits: 3});
    const calculationPriceFormat = new Intl.NumberFormat('zh-CN', {maximumSignificantDigits: 6});

    function finiteNumber(value) {
        const number = Number(value);
        return Number.isFinite(number) ? number : 0;
    }

    function numeric(value) { return Math.max(0, finiteNumber(value)); }
    function tokens(value) { return numberFormat.format(Math.floor(numeric(value))); }
    function creditsToYuan(value) { return numeric(value) / 1000000 * CNY_PER_MILLION_CREDITS; }
    function money(value, summary = false) {
        const amount = numeric(value);
        if (amount > 0 && amount < 0.0000001) return '<¥0.0000001';
        const format = summary && amount >= 0.01 ? balanceFormat : moneyFormat;
        return `¥${format.format(amount)}`;
    }
    function logUnitPrice(log) {
        if (!Number.isFinite(log.multiply)) return NaN;
        // 历史记录和新记录均保存扣费额度；换算为元/次或元/百万 token。
        return log.multiply * CNY_PER_MILLION_CREDITS / (isPerRequest(log) ? 1000000 : 1);
    }
    function logPrice(log) {
        const itemized = Number(log.type) === 2;
        if (itemized ? !Number.isFinite(log.inputm) || !Number.isFinite(log.outputm) : !Number.isFinite(log.multiply)) return '—';
        return providerPrice({format: itemized ? 'normal' : isPerRequest(log) ? 'per' : 'token',
            input: itemized ? log.inputm : logUnitPrice(log), output: log.outputm}, true);
    }
    function isPerRequest(log) { return Number(log?.type) === 1; }
    function isRecharge(log) { return Number(log?.type) === 3; }
    function logCharge(log) {
        if (!Number.isFinite(log.useage)) return '—';
        return isRecharge(log) ? `+${money(creditsToYuan(log.useage))}` : money(creditsToYuan(log.useage));
    }
    function providerName(log) {
        const name = Number(log.isauto) === 1 ? 'auto' : log.provider || '—';
        return Number(log.isswitch) === 1 ? `${name}（已切换）` : name;
    }
    function logApiKey(log) {
        return !isRecharge(log) && typeof log.apikey === 'string' && log.apikey.length >= 4 ? `sk-***${log.apikey.slice(-4)}` : '—';
    }
    function logInfo(log) {
        return typeof log.info === 'string' && log.info.trim() ? log.info : '';
    }
    function duration(value, allowZero = false) {
        if (value == null) return '—';
        const seconds = Number(value);
        return Number.isFinite(seconds) && seconds >= 0 && (allowZero || seconds > 0) && seconds <= 1e6 ? Number(seconds.toFixed(2)).toString() : '—';
    }
    function tps(log) {
        return numeric(log.total) > 0 && numeric(log.total) <= 1e6 && numeric(log.output) > 0
            ? Number((numeric(log.output) / numeric(log.total)).toFixed(2)).toString() : '—';
    }
    function timeParts(value) {
        const date = new Date(Number(value) * 1000);
        if (!Number.isFinite(date.getTime())) return ['—', ''];
        return [date.toLocaleDateString('zh-CN', {year: 'numeric', month: '2-digit', day: '2-digit'}),
            date.toLocaleTimeString('zh-CN', {hour12: false, hour: '2-digit', minute: '2-digit', second: '2-digit'})];
    }
    function node(tag, className, text) {
        const element = document.createElement(tag);
        if (className) element.className = className;
        if (text !== undefined) element.textContent = text;
        return element;
    }
    function toast(message, error = false) {
        clearTimeout(toastTimer);
        $('toast').textContent = message;
        $('toast').className = `toast${error ? ' error' : ''}`;
        $('toast').hidden = false;
        toastTimer = setTimeout(() => { $('toast').hidden = true; }, error ? 5000 : 2800);
    }

    async function api(path, body, method = 'POST') {
        const controller = new AbortController();
        const timeout = setTimeout(() => controller.abort(), 20000);
        try {
            const options = {method, credentials: 'same-origin', cache: 'no-store', signal: controller.signal};
            if (body !== undefined) {
                options.headers = {'Content-Type': 'application/json'};
                options.body = JSON.stringify(body);
            }
            const response = await fetch(path, options);
            const text = await response.text();
            let data;
            try { data = JSON.parse(text); } catch (_) { data = null; }
            const message = data?.error?.message || (typeof data?.error === 'string' ? data.error : '');
            const authMessage = message || (typeof data === 'string' ? data : data === null ? text.slice(0, 120) : '');
            if (response.status === 401 || /log\s*in|not.logged.in/i.test(authMessage)) {
                throw Object.assign(new Error('登录已失效，请重新登录。'), {auth: true});
            }
            if (!response.ok || data?.error) throw new Error(message || `请求失败（HTTP ${response.status}）`);
            if (data === null) throw new Error('服务器响应格式异常，请稍后重试。');
            return data;
        } catch (error) {
            if (error.name === 'AbortError') throw new Error('请求超时，请重试。');
            if (error instanceof TypeError) throw new Error('网络连接失败，请重试。');
            throw error;
        } finally {
            clearTimeout(timeout);
        }
    }

    function updateRefresh() {
        $('refreshButton').disabled = state.pending > 0 || state.saving;
        $('refreshButton').classList.toggle('is-loading', state.pending > 0);
        $('refreshButton').setAttribute('aria-busy', String(state.pending > 0));
    }
    async function busy(action) {
        state.pending++;
        updateRefresh();
        try { return await action(); }
        finally { state.pending--; updateRefresh(); }
    }
    function updated() {
        $('updatedAt').textContent = `最近更新 ${new Date().toLocaleTimeString('zh-CN', {hour12: false})}`;
    }
    function showMessage(id, message, {loading = false, error = false, login = false, retry} = {}) {
        const element = $(id);
        element.replaceChildren();
        element.classList.toggle('error', error);
        if (loading) element.append(node('span', 'loading-icon'));
        element.append(node('span', '', message));
        if (login) {
            const link = node('a', 'button button-primary', '登录账户');
            link.href = '/login';
            element.append(link);
        } else if (retry) {
            const button = node('button', 'button button-white', '重试');
            button.type = 'button';
            button.addEventListener('click', retry);
            element.append(button);
        }
        element.hidden = false;
    }
    function setGuest() {
        setAccountMenu(false);
        $('accountMenu').hidden = true;
        $('userLink').hidden = false;
        $('userName').textContent = '登录';
        $('userAvatar').textContent = 'N';
        $('welcomeTitle').textContent = '欢迎来到控制台';
    }
    function expireSession() {
        state.account = null;
        state.accountStatus = 'login';
        state.userRequest++;
        state.accountRequest++;
        state.stabilityRequest++;
        state.logRequest++;
        state.logs = [];
        state.logLoaded = false;
        state.logStart = -1;
        state.logLoading = false;
        state.logError = '';
        $('logRows').replaceChildren();
        $('logTable').hidden = true;
        $('exportLogs').disabled = true;
        $('recordSummary').textContent = '登录后查看 API 调用记录';
        invoice.request++;
        invoice.prefilled = false;
        if ($('invoiceDialog').open) $('invoiceDialog').close();
        $('invoiceForm').reset();
        clearInvoices();
        showMessage('invoiceState', '登录后可申请开票和查看开票记录。', {login: true});
        hideTokenDetail();
        $('tokenDetailList').replaceChildren();
        setGuest();
        renderAccount();
        renderProviders();
        showMessage('historyState', '登录后查看 API 调用日志。', {login: true});
        updateLogLoading();
    }

    async function loadUser() {
        const id = ++state.userRequest;
        try {
            const user = await api('/api/user', undefined, 'GET');
            if (id !== state.userRequest || state.loggingOut) return;
            if (!user?.name || state.accountStatus === 'login') return setGuest();
            $('userName').textContent = user.name;
            $('userAvatar').textContent = [...String(user.name)][0].toUpperCase();
            $('userMenuToggle').setAttribute('aria-label', `${user.name}，账户菜单`);
            $('userLink').hidden = true;
            $('accountMenu').hidden = false;
            $('welcomeTitle').textContent = `欢迎回来，${user.name}`;
        } catch (_) {
            if (id === state.userRequest && !state.loggingOut && !state.account) setGuest();
        }
    }
    function setAccountMenu(open) {
        const visible = open && !$('accountMenu').hidden;
        $('accountDropdown').hidden = !visible;
        $('userMenuToggle').setAttribute('aria-expanded', String(visible));
    }
    async function logout() {
        if (state.saving || state.loggingOut) return;
        state.loggingOut = true;
        state.userRequest++;
        setSaving(true);
        $('logoutButton').querySelector('span').textContent = '正在注销…';
        const controller = new AbortController();
        const timeout = setTimeout(() => controller.abort(), 20000);
        try {
            const response = await fetch('/api/logout', {method: 'POST', credentials: 'same-origin', signal: controller.signal});
            if (!response.ok) throw new Error(`注销失败（HTTP ${response.status}）`);
            expireSession();
            location.reload();
        } catch (error) {
            toast(error.name === 'AbortError' ? '注销请求超时，请重试。' : error.message || '注销失败，请重试。', true);
        } finally {
            clearTimeout(timeout);
            state.loggingOut = false;
            setSaving(false);
            $('logoutButton').querySelector('span').textContent = '注销登录';
        }
    }
    async function loadAccount() {
        const id = ++state.accountRequest;
        state.accountStatus = 'loading';
        renderAccount();
        renderProviders();
        await busy(async () => {
            try {
                const data = normalizeAccountData(await api('/api/gpt5_apikey', {}));
                if (id !== state.accountRequest) return;
                if (!validAccountData(data)) throw new Error('服务器返回的账户数据异常。');
                state.account = data;
                state.accountStatus = 'ready';
                updated();
            } catch (error) {
                if (id !== state.accountRequest) return;
                if (error.auth) return expireSession();
                state.account = null;
                state.accountStatus = 'error';
                state.accountError = error.message;
            }
            renderAccount();
            renderProviders();
            if (state.page === 'overview' && state.accountStatus === 'ready') await loadOverviewUsage();
        });
    }
    function setKeyVisible(input, toggle, visible) {
        input.type = visible ? 'text' : 'password';
        const label = input.labels[0]?.textContent || 'API Key';
        toggle.title = (visible ? '隐藏 ' : '显示 ') + label;
        toggle.setAttribute('aria-label', toggle.title);
        toggle.setAttribute('aria-pressed', String(visible));
    }
    function updateKeyButtons() {
        const ready = state.accountStatus === 'ready';
        $('createApiKey').disabled = state.saving || !ready;
        document.querySelectorAll('#keyList .key-action').forEach(button => { button.disabled = state.saving; });
        document.querySelectorAll('#keyList .key-name-value').forEach(input => { input.disabled = state.saving || !ready; });
    }
    function renderKeyList() {
        const list = $('keyList');
        list.replaceChildren();
        const ready = state.accountStatus === 'ready';
        const keys = ready ? accountKeys() : [];
        const mkBtn = (cls, iconId, title) => {
            const button = node('button', cls);
            button.type = 'button';
            button.title = title;
            button.setAttribute('aria-label', title);
            const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
            svg.classList.add('icon');
            const use = document.createElementNS('http://www.w3.org/2000/svg', 'use');
            use.setAttribute('href', iconId);
            svg.append(use);
            button.append(svg);
            return button;
        };
        if (!keys.length) {
            const panel = node('section', 'panel key-panel');
            const heading = node('div', 'panel-heading');
            heading.append(node('h2', '', 'API Key'));
            const fields = node('div', 'key-fields');
            const empty = node('div', 'field');
            empty.append(node('p', '', ready ? '还没有 API Key，点击下方按钮新建一个。' : '登录后创建和管理 API Key。'));
            fields.append(empty);
            panel.append(heading, fields);
            list.append(panel);
            updateKeyButtons();
            return;
        }
        keys.forEach((item, index) => {
            const label = `API Key${index + 1}`;
            const panel = node('section', 'panel key-panel');
            panel.setAttribute('aria-labelledby', `keyTitle${index}`);
            const heading = node('div', 'panel-heading');
            const h2 = node('h2', '', label);
            h2.id = `keyTitle${index}`;
            const icon = node('span', 'quick-icon accent-soft');
            const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
            svg.classList.add('icon');
            const use = document.createElementNS('http://www.w3.org/2000/svg', 'use');
            use.setAttribute('href', '#i-key');
            svg.append(use);
            icon.append(svg);
            h2.prepend(icon);
            heading.append(h2, node('span', 'tag', '账户密钥'));
            panel.append(heading);
            const fields = node('div', 'key-fields');
            const keyField = node('div', 'field');
            const keyLabel = node('label', '', label);
            const keyInputId = `apiKeyValue${index}`;
            keyLabel.htmlFor = keyInputId;
            const keyGroup = node('div', 'input-group');
            const keyInput = node('input', 'api-key-value');
            keyInput.id = keyInputId;
            keyInput.type = 'password';
            keyInput.readOnly = true;
            keyInput.value = item.key;
            keyInput.setAttribute('autocomplete', 'off');
            keyInput.spellcheck = false;
            const toggle = mkBtn('icon-button key-action', '#i-eye', `显示 ${label}`);
            toggle.addEventListener('click', () => setKeyVisible(keyInput, toggle, keyInput.type === 'password'));
            const copyBtn = mkBtn('icon-button key-action', '#i-copy', `复制 ${label}`);
            copyBtn.addEventListener('click', () => copyValue(keyInput.id, label));
            keyGroup.append(keyInput, toggle, copyBtn);
            keyField.append(keyLabel, keyGroup);
            const nameField = node('div', 'field');
            const nameLabel = node('label', '', '备注名');
            const nameId = `apiKeyName${index}`;
            nameLabel.htmlFor = nameId;
            const nameGroup = node('div', 'input-group');
            const nameInput = node('input', 'key-name-value');
            nameInput.id = nameId;
            nameInput.type = 'text';
            nameInput.value = item.name || '';
            nameInput.placeholder = '备注（可选）';
            nameInput.maxLength = 85; // 后端限制255字节，汉字占3字节
            nameInput.setAttribute('autocomplete', 'off');
            nameInput.spellcheck = false;
            nameInput.addEventListener('change', () => renameKey(item.key, nameInput));
            nameGroup.append(nameInput);
            nameField.append(nameLabel, nameGroup);
            const baseField = node('div', 'field');
            const baseLabel = node('label', '', 'Base URL');
            const baseId = `baseUrlValue${index}`;
            baseLabel.htmlFor = baseId;
            const baseGroup = node('div', 'input-group');
            const baseInput = node('input');
            baseInput.id = baseId;
            baseInput.type = 'text';
            baseInput.value = 'https://api.neuqboard.cn/v1';
            baseInput.readOnly = true;
            baseInput.spellcheck = false;
            const baseCopy = mkBtn('icon-button key-action', '#i-copy', '复制 Base URL');
            baseCopy.addEventListener('click', () => copyValue(baseId, 'Base URL'));
            baseGroup.append(baseInput, baseCopy);
            baseField.append(baseLabel, baseGroup);
            fields.append(keyField, nameField, baseField);
            panel.append(fields);
            panel.append(createKeyUsage(item, label));
            const footer = node('div', 'key-footer');
            const createdText = `使用「模型广场 ${index + 1}」中选择的渠道` +
                (item.created ? ` · 创建于 ${new Date(item.created * 1000).toLocaleString('zh-CN', {hour12: false})}` : '');
            footer.append(node('p', '', createdText));
            const delBtn = node('button', 'button button-danger-soft key-action', '删除密钥');
            delBtn.type = 'button';
            delBtn.addEventListener('click', () => openDeleteDialog(item.key, label));
            footer.append(delBtn);
            panel.append(footer);
            list.append(panel);
        });
        updateKeyButtons();
    }
    function createKeyUsage(item, label) {
        const usage = item.usage || {all: {tokens: 0, useage: 0, calls: 0}, today: {tokens: 0, useage: 0, calls: 0}};
        const panel = node('section', 'key-usage');
        panel.setAttribute('aria-label', `${label} 用量`);
        const head = node('div', 'key-usage-head');
        const titleBox = node('div', 'key-usage-title');
        titleBox.append(node('h3', '', '用量'), node('p', '', '当前 API Key · 用量统计'));
        const periods = node('div', 'key-usage-periods');
        periods.setAttribute('role', 'group');
        periods.setAttribute('aria-label', `${label} 用量统计范围`);
        let period = keyUsagePeriod[item.key] || 'all';
        const metrics = {};
        const makeMetric = (field, title) => {
            const metric = node('div', 'key-usage-metric');
            metric.append(node('span', 'key-usage-metric-label', title));
            const value = node('strong', 'key-usage-metric-value', '—');
            const hint = node('small', 'key-usage-metric-hint', '');
            metric.append(value, hint);
            metrics[field] = {value, hint};
            return metric;
        };
        const summary = node('div', 'key-usage-summary');
        summary.append(makeMetric('tokens', 'Token 用量'), makeMetric('useage', '消费金额'), makeMetric('calls', '调用次数'));
        const details = node('details', 'key-usage-details');
        if (keyUsageOpen[item.key]) details.open = true;
        details.addEventListener('toggle', () => { keyUsageOpen[item.key] = details.open; });
        details.append(node('summary', '', '详细用量'));
        const table = node('table', 'key-usage-table');
        const thead = node('thead');
        const headRow = node('tr');
        ['范围', 'Token 用量', '消费金额', '调用次数'].forEach(text => {
            const th = node('th', '', text);
            th.scope = 'col';
            headRow.append(th);
        });
        thead.append(headRow);
        const tbody = node('tbody');
        [['today', '今日'], ['all', '累计']].forEach(([key, text]) => {
            const tr = node('tr');
            const th = node('th', '', text);
            th.scope = 'row';
            tr.append(th,
                node('td', '', tokens(usage[key].tokens)),
                node('td', '', money(creditsToYuan(usage[key].useage))),
                node('td', '', tokens(usage[key].calls)));
            tbody.append(tr);
        });
        table.append(thead, tbody);
        details.append(table);
        const renderPeriod = () => {
            const data = usage[period] || usage.all;
            const tokenText = usageCompactNumber.format(data.tokens);
            metrics.tokens.value.textContent = tokenText;
            metrics.tokens.value.title = `${tokens(data.tokens)} Tokens`;
            metrics.tokens.hint.textContent = period === 'today' ? '今日 Tokens' : '累计 Tokens';
            const costValue = creditsToYuan(data.useage);
            const costText = money(costValue, true);
            metrics.useage.value.textContent = costText;
            metrics.useage.value.title = money(costValue);
            metrics.useage.value.style.fontSize = costText.length > 11 ? '17px' : costText.length > 8 ? '21px' : '';
            metrics.useage.hint.textContent = period === 'today' ? '今日消费 · 元' : '累计消费 · 元';
            metrics.calls.value.textContent = tokens(data.calls);
            metrics.calls.value.title = `${tokens(data.calls)} 次调用`;
            metrics.calls.hint.textContent = period === 'today' ? '今日调用' : '累计调用';
            periods.querySelectorAll('button').forEach(button => button.setAttribute('aria-pressed', String(button.dataset.keyUsagePeriod === period)));
        };
        [['all', '累计'], ['today', '今日']].forEach(([value, text]) => {
            const button = node('button', '', text);
            button.type = 'button';
            button.dataset.keyUsagePeriod = value;
            button.addEventListener('click', () => {
                period = value;
                keyUsagePeriod[item.key] = value;
                renderPeriod();
            });
            periods.append(button);
        });
        renderPeriod();
        head.append(titleBox, periods);
        panel.append(head, summary, createKeyLimit(item, label), details);
        return panel;
    }
    function createKeyLimit(item, label) {
        const panel = node('div', 'key-limit');
        const row = node('div', 'key-limit-row');
        const limit = item.limit;
        const spent = numeric(item.usage?.all.useage);
        const reached = limit > 0 && spent >= limit;
        const status = node('span', reached ? 'error-text' : '', '累计消费限额：不限额');
        const edit = node('button', 'text-link key-action', limit ? '调整限额' : '设置限额');
        edit.type = 'button';
        edit.setAttribute('aria-haspopup', 'dialog');
        edit.addEventListener('click', () => openKeyLimit(item, label, spent));
        row.append(status, edit);
        panel.append(row);
        if (limit) {
            status.textContent = `累计消费限额：${money(creditsToYuan(limit), true)} · ${reached ? '已达限额' : '剩余 ' + money(creditsToYuan(limit - spent), true)}`;
            const track = node('div', reached ? 'quota-track exhausted' : 'quota-track');
            const fill = node('div');
            fill.style.width = `${Math.min(100, spent / limit * 100)}%`;
            track.append(fill);
            panel.append(track);
        }
        return panel;
    }
    function openKeyLimit(item, label, spent) {
        const dialog = $('keyLimitDialog');
        const amount = $('keyLimitAmount');
        const error = $('keyLimitError');
        $('keyLimitUsage').textContent = `${label}（尾号 ${item.key.slice(-4)}）已累计消费 ${money(creditsToYuan(spent))}`;
        amount.value = item.limit ? creditsToYuan(item.limit).toFixed(2) : '';
        $('removeKeyLimit').hidden = !item.limit;
        error.hidden = true;
        const save = async limit => {
            if (state.saving || state.accountStatus !== 'ready') return;
            error.hidden = true;
            setSaving(true);
            try {
                const data = normalizeAccountData(await api('/api/gpt5_apikey', {limit_key: item.key, limit}));
                if (!validAccountData(data) || data.key?.[item.key]?.limit !== limit)
                    throw new Error('限额未保存，请刷新后重试。');
                if (state.accountStatus !== 'ready') return;
                state.account = data;
                dialog.close();
                renderAccount();
                toast(limit ? '消费限额已保存' : '消费限额已解除');
            } catch (err) {
                if (err.auth) { dialog.close(); expireSession(); }
                if (!dialog.open) return toast(err.message, true);
                error.textContent = err.message;
                error.hidden = false;
            } finally {
                setSaving(false);
            }
        };
        $('keyLimitForm').onsubmit = event => {
            event.preventDefault();
            const cents = Math.round(amount.valueAsNumber * 100);
            save(Math.ceil(cents * 1000000 / (100 * CNY_PER_MILLION_CREDITS)));
        };
        $('removeKeyLimit').onclick = () => save(0);
        dialog.showModal();
    }
    function accountAmounts() {
        const used = finiteNumber(state.account?.token_used);
        const limit = finiteNumber(state.account?.token_limit);
        return {used, limit, remaining: limit - used};
    }
    function accountMoney(credits, summary = false) {
        return (credits < 0 ? '-' : '') + money(creditsToYuan(Math.abs(credits)), summary);
    }
    function renderAccount() {
        const ready = state.accountStatus === 'ready';
        renderKeyList();
        renderModelNav();
        updateKeyButtons();
        for (const id of ['overviewState', 'credentialsState']) {
            $(id).hidden = ready;
            if (state.accountStatus === 'loading') showMessage(id, '正在加载账户信息…', {loading: true});
            if (state.accountStatus === 'login') showMessage(id, id === 'credentialsState' ? '登录后管理 API Key。' : '登录后查看用量与余额。', {login: true});
            if (state.accountStatus === 'error') showMessage(id, state.accountError, {error: true, retry: loadAccount});
        }
        const {used, limit, remaining} = accountAmounts();
        [['tokenUsed', used], ['tokenLimit', limit], ['tokenRemaining', remaining]].forEach(([id, value]) => {
            $(id).textContent = ready ? accountMoney(value, true) : '—';
            $(id).title = ready ? accountMoney(value) : '';
        });
        $('quotaUsed').textContent = ready ? accountMoney(used) : '—';
        $('quotaRemaining').textContent = ready ? accountMoney(remaining) : '—';
        const percent = limit > 0 ? used / limit * 100 : remaining < 0 ? 100 : 0;
        const progress = ready ? Math.max(0, Math.min(100, percent)) : 0;
        $('usagePercent').textContent = ready ? `${Number(percent.toFixed(1))}%` : '—';
        $('quotaFill').style.width = `${progress}%`;
        $('quotaProgress').classList.toggle('exhausted', ready && remaining <= 0);
        if (ready) $('quotaProgress').setAttribute('aria-valuenow', String(progress));
        else $('quotaProgress').removeAttribute('aria-valuenow');
        $('quotaNote').textContent = ready && remaining <= 0 ? `当前余额为 ${accountMoney(remaining, true)}，请留意账户余额。` : '金额单位为人民币';
        if (!ready) {
            overviewUsage.request++;
            overviewUsage.status = 'idle';
            overviewUsage.rows = [];
        }
        renderOverviewUsage();
        renderWallet();
        const noticesAllowed = canShowNotices();
        $('noticePanel').hidden = !noticesAllowed;
        if (!noticesAllowed && $('noticeDialog').open) $('noticeDialog').close();
        updateNoticeBell();
    }

    function renderWallet() {
        const ready = state.accountStatus === 'ready';
        const {used, limit, remaining} = accountAmounts();
        $('walletBalance').textContent = ready ? accountMoney(remaining, true) : '—';
        $('walletLimit').textContent = ready ? accountMoney(limit) : '—';
        $('walletUsed').textContent = ready ? accountMoney(used) : '—';
        const admin = ready && state.account?.admin === true;
        $('walletBuy').hidden = !admin;
        $('walletRedeem').hidden = !admin;
        $('cardCode').disabled = !ready || wallet.submitting;
        $('redeemButton').disabled = !ready || wallet.submitting;
        $('redeemButton').textContent = wallet.submitting ? '兑换中…' : '兑换';
        if (!ready) {
            if (state.accountStatus === 'loading') showMessage('walletState', '正在加载账户信息…', {loading: true});
            if (state.accountStatus === 'login') showMessage('walletState', '登录后可查看余额。', {login: true});
            if (state.accountStatus === 'error') showMessage('walletState', state.accountError, {error: true, retry: loadAccount});
        } else {
            $('walletState').hidden = true;
        }
    }
    function setRedeemMessage(message, error = false) {
        const element = $('redeemState');
        element.hidden = !message;
        element.className = `redeem-state${error ? ' error' : ''}`;
        element.textContent = message || '';
    }
    async function submitRedeem(event) {
        event.preventDefault();
        if (wallet.submitting || state.accountStatus !== 'ready') return;
        const input = $('cardCode');
        const code = input.value.trim();
        if (!CARD_CODE_PATTERN.test(code)) {
            setRedeemMessage('兑换码格式不正确，请检查后重试。', true);
            input.focus();
            return;
        }
        wallet.submitting = true;
        setRedeemMessage('正在兑换…');
        renderWallet();
        try {
            const response = await fetch('/api/card_redeem', {
                method: 'POST', credentials: 'same-origin', cache: 'no-store',
                headers: {'Content-Type': 'application/json'}, body: JSON.stringify({card: code})
            });
            const text = await response.text();
            let data = null;
            try { data = text ? JSON.parse(text) : null; } catch (_) { data = null; }
            const message = data?.error?.message || '';
            if (response.status === 401) {
                expireSession();
                throw new Error('登录已失效，请重新登录。');
            }
            if (!response.ok || message) throw new Error(message || `兑换失败（HTTP ${response.status}）`);
            setRedeemMessage('兑换成功，额度已到账。');
            input.value = '';
            toast('兑换成功');
            await Promise.allSettled([loadAccount()]);
        } catch (error) {
            if (error instanceof TypeError) setRedeemMessage('网络连接失败，请重试。', true);
            else setRedeemMessage(error.message || '兑换失败，请稍后重试。', true);
        } finally {
            wallet.submitting = false;
            renderWallet();
        }
    }
    function usageDay() { return Math.floor((Date.now() / 1000 + 8 * 3600) / 86400); }
    function updateInvoiceButtons() {
        $('invoiceAll').disabled = invoice.available <= 0 || invoice.submitting;
        $('invoiceSubmit').disabled = $('invoiceAll').disabled || !$('invoiceRefundConfirmed').checked;
    }
    function clearInvoices() {
        invoice.available = 0;
        $('invoiceAvailable').textContent = '—';
        $('invoiceRows').replaceChildren();
        $('invoiceTable').hidden = $('invoiceEmpty').hidden = true;
        updateInvoiceButtons();
    }
    async function downloadInvoice(id, button) {
        button.disabled = true;
        try {
            const response = await fetch(`/api/invoice_download/${encodeURIComponent(id)}`, {cache: 'no-store'});
            if (response.status === 401) return expireSession();
            if (!response.ok) throw new Error('发票文件暂不可用，请联系管理员。');
            const link = node('a');
            link.download = response.headers.get('Content-Disposition')?.match(/filename="([^"]+)"/)?.[1] || `invoice-${id}`;
            link.href = URL.createObjectURL(await response.blob());
            link.click();
            setTimeout(() => URL.revokeObjectURL(link.href), 60000);
        } catch (error) {
            toast(error.message || '发票下载失败，请重试。', true);
        } finally {
            button.disabled = false;
        }
    }
    function renderInvoices({available_cents: available, records}) {
        if (!Number.isSafeInteger(available) || available < 0 || !Array.isArray(records)) throw new Error('开票数据异常，请刷新重试。');
        const rows = document.createDocumentFragment();
        for (const record of records) {
            const row = node('tr');
            for (const text of [record.created_at, record.title, `¥${record.amount_yuan}`, record.email, record.issued ? '已开票' : '开票中']) {
                row.append(node('td', '', text));
            }
            const action = node('td');
            if (record.issued) {
                const button = node('button', 'text-link', '下载发票');
                button.type = 'button';
                button.addEventListener('click', () => downloadInvoice(record.id, button));
                action.append(button);
            } else action.textContent = '—';
            row.append(action);
            rows.append(row);
        }
        $('invoiceRows').replaceChildren(rows);
        $('invoiceTable').hidden = !records.length;
        $('invoiceEmpty').hidden = !!records.length;
        invoice.available = available;
        $('invoiceAvailable').textContent = money(available / 100, true);
        $('invoiceAmount').max = (available / 100).toFixed(2);
        if (!invoice.prefilled && records.length && !$('invoiceTitle').value && !$('invoiceEmail').value && !$('invoiceTaxId').value) {
            const last = records[0];
            $('invoicePersonal').checked = last.type === '个人';
            setInvoiceType($('invoicePersonal').checked);
            $('invoiceTitle').value = last.title;
            $('invoiceTaxId').value = last.tax_id;
            $('invoiceEmail').value = last.email;
        }
        invoice.prefilled = true;
        $('invoiceState').hidden = true;
        updateInvoiceButtons();
        updated();
    }
    async function loadInvoices() {
        if (invoice.submitting) return;
        const request = ++invoice.request;
        clearInvoices();
        showMessage('invoiceState', '正在加载开票信息…', {loading: true});
        await busy(async () => {
            try {
                const data = await api('/api/invoices', undefined, 'GET');
                if (request === invoice.request) renderInvoices(data);
            } catch (error) {
                if (request !== invoice.request) return;
                if (error.auth) return expireSession();
                showMessage('invoiceState', error.message, {error: true, retry: loadInvoices});
            }
        });
    }
    function reviewInvoice(event) {
        event.preventDefault();
        if (invoice.submitting || $('invoiceSubmit').disabled) return;
        const personal = $('invoicePersonal').checked;
        const details = {
            amount_cents: Math.round($('invoiceAmount').valueAsNumber * 100), available_cents: invoice.available,
            type: personal ? '个人' : '企业 / 单位', title: $('invoiceTitle').value.trim(),
            tax_id: personal ? '' : $('invoiceTaxId').value.trim(), email: $('invoiceEmail').value.trim(),
            refund_confirmed: $('invoiceRefundConfirmed').checked
        };
        if (!details.title) return toast('请填写发票抬头。', true);
        const lines = [`开票金额：${money(details.amount_cents / 100, true)}`, `抬头类型：${details.type}`, `发票抬头：${details.title}`];
        if (!personal) lines.push(`纳税人识别号：${details.tax_id}`);
        lines.push(`接收邮箱：${details.email}`);
        $('invoiceSummary').textContent = lines.join('\n');
        $('invoiceConfirm').onclick = () => submitInvoice(details);
        $('invoiceDialog').showModal();
    }
    async function submitInvoice(details) {
        if (invoice.submitting || state.saving) return;
        invoice.submitting = true;
        setSaving(true);
        $('invoiceDialog').close();
        $('invoiceForm').inert = true;
        updateInvoiceButtons();
        showMessage('invoiceState', '正在提交开票申请…', {loading: true});
        let submitted = false;
        try {
            const result = await api('/api/invoices', details);
            if (result.ok !== true) throw new Error('请核对开票记录，确认申请是否已提交。');
            submitted = true;
            $('invoiceAmount').value = '';
            $('invoiceRefundConfirmed').checked = false;
            toast('已提交开票申请');
        } catch (error) {
            if (error.auth) return expireSession();
            toast(error.message, true);
        } finally {
            invoice.submitting = false;
            $('invoiceForm').inert = false;
            setSaving(false);
        }
        if (submitted) $('invoiceRecordsTab').click();
        else loadInvoices();
    }

    async function loadOverviewUsage() {
        if (state.page !== 'overview' || state.accountStatus !== 'ready') return renderOverviewUsage();
        if (overviewUsage.status === 'loading') return;
        const id = ++overviewUsage.request;
        const day = usageDay();
        overviewUsage.status = 'loading';
        overviewUsage.rows = [];
        renderOverviewUsage();
        await busy(async () => {
            try {
                const data = await api('/api/gpt4_askuseage');
                if (id !== overviewUsage.request) return;
                if (!data || typeof data !== 'object' || Array.isArray(data)) throw new Error('用量数据格式异常，请稍后重试。');
                const rows = Object.entries(data).map(([model, uses]) => {
                    for (const period of ['today', 'all']) {
                        if (!uses?.[period] || !['tokens', 'useage'].every(field => Number.isFinite(uses[period][field]) && uses[period][field] >= 0)) {
                            throw new Error('用量数据格式异常，请稍后重试。');
                        }
                    }
                    return {model, today: uses.today, all: uses.all};
                });
                overviewUsage.rows = rows;
                overviewUsage.status = 'ready';
                overviewUsage.day = day;
            } catch (error) {
                if (id !== overviewUsage.request) return;
                if (error.auth) return expireSession();
                overviewUsage.status = 'error';
                overviewUsage.error = error.message;
            }
            renderOverviewUsage();
        });
    }
    function renderOverviewUsage() {
        const ready = state.accountStatus === 'ready' && overviewUsage.status === 'ready';
        const period = overviewUsage.period;
        const periodLabel = period === 'all' ? '累计' : '今日';
        // 先固定模型颜色，再筛选今日用量，切换范围时保持颜色一致。
        const rows = ready ? [...overviewUsage.rows]
            .sort((a, b) => b.all.useage - a.all.useage || b.all.tokens - a.all.tokens || a.model.localeCompare(b.model))
            .map((row, index) => ({...row, index, color: usageColors[index] || `hsl(${(index * 137.508 + 20) % 360} 55% 52%)`}))
            .filter(row => period === 'all' || row.today.tokens > 0 || row.today.useage > 0) : [];
        const total = rows.reduce((sum, row) => ({tokens: sum.tokens + row[period].tokens, useage: sum.useage + row[period].useage}), {tokens: 0, useage: 0});
        function highlight(row) {
            document.querySelectorAll('#overviewPage [data-usage-model]').forEach(element => {
                const active = !!row && Number(element.dataset.usageModel) === row.index;
                element.classList.toggle('is-active', active);
                element.classList.toggle('is-muted', !!row && !active);
            });
            const value = row ? row[period] : total;
            const tokenValue = $('usageTokenValue'), costValue = $('usageCostValue');
            tokenValue.textContent = ready ? usageCompactNumber.format(value.tokens) : '—';
            tokenValue.title = ready ? `${tokens(value.tokens)} Tokens` : '';
            costValue.textContent = ready ? money(creditsToYuan(value.useage), true) : '—';
            costValue.title = ready ? money(creditsToYuan(value.useage)) : '';
            costValue.style.fontSize = costValue.textContent.length > 11 ? '17px' : costValue.textContent.length > 8 ? '21px' : '';
            $('usageTokenLabel').textContent = row ? row.model : `${periodLabel} Tokens`;
            $('usageCostLabel').textContent = row ? row.model : `${periodLabel}消费 · 元`;
        }
        drawUsageDonut('usageTokenChart', rows, period, 'tokens', total.tokens, highlight);
        drawUsageDonut('usageCostChart', rows, period, 'useage', total.useage, highlight);
        highlight(null);
        $('usageTokenHint').textContent = ready && total.tokens === 0 ? `${periodLabel}暂无 Token 用量` : '按实际 Token 用量统计';
        $('usageCostHint').textContent = ready && total.useage === 0 ? `${periodLabel}暂无消费` : '按实际消费金额统计';
        document.querySelectorAll('[data-usage-period]').forEach(button => button.setAttribute('aria-pressed', String(button.dataset.usagePeriod === period)));
        $('usageRows').replaceChildren();
        $('usageTable').hidden = true;
        $('usageModelCount').textContent = ready ? tokens(rows.length) : '—';
        if (state.accountStatus === 'login') return showMessage('usageState', '登录后查看用量统计。', {login: true});
        if (state.accountStatus === 'error') return showMessage('usageState', '账户信息加载失败，暂时无法获取用量。', {error: true, retry: loadAccount});
        if (overviewUsage.status === 'error') return showMessage('usageState', overviewUsage.error, {error: true, retry: loadOverviewUsage});
        if (!ready) return showMessage('usageState', '正在加载用量…', {loading: true});
        if (!rows.length) return showMessage('usageState', period === 'today' ? '今日暂无模型用量。' : '当前账户暂无模型用量数据。');
        const fragment = document.createDocumentFragment();
        for (const row of rows) {
            const tr = node('tr');
            tr.dataset.usageModel = row.index;
            tr.tabIndex = 0;
            tr.addEventListener('pointerenter', () => highlight(row));
            tr.addEventListener('pointerleave', () => highlight(null));
            tr.addEventListener('focus', () => highlight(row));
            tr.addEventListener('blur', () => highlight(null));
            const model = node('td');
            const name = node('div', 'usage-model-name');
            const dot = node('span', 'usage-model-dot');
            dot.style.background = row.color;
            dot.setAttribute('aria-hidden', 'true');
            name.append(dot, node('span', '', row.model));
            model.append(name);
            tr.append(model);
            for (const field of ['tokens', 'useage']) {
                const cell = node('td');
                const value = row[period][field];
                cell.append(node('span', 'usage-value', field === 'tokens' ? tokens(value) : money(creditsToYuan(value))),
                    node('span', 'usage-share-label', usageShare(value, total[field])));
                tr.append(cell);
            }
            fragment.append(tr);
        }
        $('usageRows').append(fragment);
        $('usageTable').hidden = false;
        $('usageState').hidden = true;
    }
    function usageShare(value, total) {
        const percent = total > 0 ? value / total * 100 : 0;
        return percent > 0 && percent < 0.1 ? '<0.1%' : `${Number(percent.toFixed(1))}%`;
    }
    function drawUsageDonut(id, rows, period, field, total, highlight) {
        const svg = $(id);
        const ns = 'http://www.w3.org/2000/svg';
        svg.replaceChildren();
        const circle = () => {
            const element = document.createElementNS(ns, 'circle');
            element.setAttribute('cx', '120');
            element.setAttribute('cy', '120');
            element.setAttribute('r', '88');
            return element;
        };
        const track = circle();
        track.setAttribute('class', 'usage-donut-track');
        track.setAttribute('aria-hidden', 'true');
        svg.append(track);
        if (total <= 0) return;
        const parts = rows.filter(row => row[period][field] > 0);
        let offset = 0;
        for (const row of parts) {
            const value = row[period][field];
            const share = value / total * 100;
            const gap = parts.length > 1 ? Math.min(0.6, share * 0.08) : 0;
            const segment = circle();
            segment.setAttribute('class', 'usage-segment');
            segment.setAttribute('stroke', row.color);
            segment.setAttribute('pathLength', '100');
            segment.setAttribute('stroke-dasharray', `${share - gap} ${100 - share + gap}`);
            segment.setAttribute('stroke-dashoffset', String(-offset));
            segment.setAttribute('transform', 'rotate(-90 120 120)');
            segment.setAttribute('tabindex', '0');
            segment.setAttribute('role', 'img');
            segment.dataset.usageModel = row.index;
            const description = `${row.model}：${field === 'tokens' ? `${tokens(value)} Tokens` : money(creditsToYuan(value))}，占比 ${usageShare(value, total)}`;
            segment.setAttribute('aria-label', description);
            const title = document.createElementNS(ns, 'title');
            title.textContent = description;
            segment.append(title);
            segment.addEventListener('pointerenter', () => highlight(row));
            segment.addEventListener('pointerleave', () => highlight(null));
            segment.addEventListener('focus', () => highlight(row));
            segment.addEventListener('blur', () => highlight(null));
            svg.append(segment);
            offset += share;
        }
    }
    async function loadModels() {
        const id = ++state.modelRequest;
        state.modelStatus = 'loading';
        updateNoticeBell();
        showMessage('noticeState', '正在加载公告…', {loading: true});
        $('noticeList').replaceChildren();
        $('noticeCount').textContent = '—';
        $('allNoticesButton').hidden = true;
        renderProviders();
        await busy(async () => {
            try {
                const data = await api('/api/gpt5_model_list');
                if (id !== state.modelRequest) return;
                if (!data || typeof data !== 'object' || Array.isArray(data)) throw new Error('模型数据格式异常。');
                state.models = data;
                state.modelStatus = 'ready';
                renderNotices(data.notice);
            } catch (error) {
                if (id !== state.modelRequest) return;
                state.models = null;
                state.modelStatus = 'error';
                updateNoticeBell();
                state.modelError = error.message;
                showMessage('noticeState', `公告加载失败：${error.message}`, {error: true, login: error.auth, retry: loadModels});
            }
            renderProviders();
        });
    }
    function renderNotices(raw) {
        const notices = (Array.isArray(raw) ? raw : []).filter(item => typeof item?.content === 'string' && item.content.trim());
        $('noticeList').replaceChildren();
        $('allNoticeList').replaceChildren();
        notices.forEach((notice, index) => {
            const item = node('li');
            item.append(node('span', 'notice-dot'), node('p', 'notice-content', notice.content));
            if (typeof notice.time === 'string' && notice.time.trim()) item.append(node('span', 'notice-time', notice.time));
            if (index < 3) $('noticeList').append(item.cloneNode(true));
            $('allNoticeList').append(item);
        });
        $('noticeCount').textContent = String(notices.length);
        $('allNoticesButton').hidden = notices.length <= 3;
        $('noticeState').hidden = notices.length > 0;
        if (!notices.length) showMessage('noticeState', '暂无公告，有新的消息会在这里告诉你。');
        $('noticeDialogEmpty').hidden = notices.length > 0;
        noticeSnapshot = JSON.stringify(notices.map(({content, time}) => [content, typeof time === 'string' ? time : '']));
        updateNoticeBell();
    }
    function canShowNotices() {
        return state.accountStatus === 'ready' && state.account?.admin === true;
    }
    function updateNoticeBell() {
        const bell = $('noticeBell');
        bell.hidden = !canShowNotices();
        bell.disabled = state.modelStatus !== 'ready';
        const unread = !bell.hidden && !bell.disabled && noticeSnapshot !== (readNotices ?? '[]');
        bell.classList.toggle('unread', unread);
        bell.title = unread ? '公告（有更新）' : '公告';
        bell.setAttribute('aria-label', bell.title);
    }
    function showNotices() {
        if (!canShowNotices() || state.modelStatus !== 'ready' || $('noticeDialog').open) return;
        $('noticeDialog').showModal();
        readNotices = noticeSnapshot;
        try { localStorage.setItem(NOTICE_READ_KEY, readNotices); } catch (_) {}
        updateNoticeBell();
    }

    function providerConfig(config, id) { return id === 'auto' ? config?.auto : state.models?.provider?.[id]; }
    function availableProviders(config) {
        if (!Array.isArray(config?.provider)) return [];
        const accessible = id => state.models?.provider?.[id] && (state.account?.admin === true || state.models.provider[id].public === true);
        return config.provider.filter(id => id === 'auto'
            ? Array.isArray(config.auto?.provider) && config.auto.provider.some(accessible) : accessible(id));
    }
    function isPriceObject(value) {
        return value !== null && typeof value === 'object' && !Array.isArray(value);
    }
    function mergePrice(base, overrides) {
        const price = isPriceObject(base) ? {...base} : {};
        if (!isPriceObject(overrides)) return price;
        for (const [key, value] of Object.entries(overrides)) {
            price[key] = isPriceObject(price[key]) && isPriceObject(value) ? mergePrice(price[key], value) : value;
        }
        return price;
    }
    function modelProviderPrice(config, id) {
        const price = mergePrice(config.price, providerConfig(config, id)?.price);
        if (price.format === 'openrouter' && price.dollar !== true) price.multiply = priceMultiplier(price) / 7;
        return price;
    }
    function priceMultiplier(price, dollar2cny = 0) {
        const multiplier = Number.isFinite(price.multiply) ? price.multiply : 1;
        return multiplier * (price.dollar === true && dollar2cny > 0 ? dollar2cny : 1);
    }
    function priceColumns(price) {
        if (price.format === 'deepseek') {
            return [{label: '非高峰', price, factor: 1}, {label: '高峰', price, factor: 2}];
        }
        if (price.format === 'openrouter') return [{price: price.rates, factor: 1}];
        if (price.format === 'lengthdouble') {
            const threshold = tokens(price.length);
            return [{label: `≤ ${threshold} tokens`, price, factor: 1},
                {label: `> ${threshold} tokens`, price: price.newprice, factor: 1}];
        }
        return [{price, factor: 1}];
    }
    function officialPriceRatio(official, price) {
        if (!priceFormats.has(official?.format) || official.format !== price.format) return null;
        if (official.format === 'lengthdouble' && official.length !== price.length) return null;
        const fields = ['per', 'token'].includes(official.format) ? ['input']
            : ['input', 'output', 'cache', 'makecache', 'makecache_1h', 'websearch'];
        const officialColumns = priceColumns(official);
        const providerColumns = priceColumns(price);
        const dollar2cny = numeric(state.models?.dollar2cny);
        if (official.dollar === true && dollar2cny <= 0) return null;
        const officialMultiplier = priceMultiplier(official, dollar2cny);
        const providerMultiplier = priceMultiplier(price);
        let ratio = null;
        for (let i = 0; i < officialColumns.length; i++) {
            for (const field of fields) {
                const amount = (column, multiplier) => {
                    let value = column.price?.[field];
                    if (field === 'makecache_1h' && !Number.isFinite(value)) value = column.price?.makecache;
                    return numeric(value) * column.factor * multiplier;
                };
                const base = amount(officialColumns[i], officialMultiplier);
                const current = amount(providerColumns[i], providerMultiplier);
                if (!Number.isFinite(base) || !Number.isFinite(current) || base < 0 || current < 0) return null;
                if (base === 0) {
                    if (current !== 0) return null;
                    continue;
                }
                const value = current / base;
                if (!Number.isFinite(value)) return null;
                if (ratio === null) ratio = value;
                else if (Math.abs(value - ratio) > Math.max(Math.abs(value), Math.abs(ratio)) * 1e-9) return null;
            }
        }
        return ratio;
    }
    function providerPrice(price, compact = false) {
        if (!priceFormats.has(price?.format)) return '价格未配置';
        const multiplier = priceMultiplier(price);
        const format = amount => compact ? `¥${summaryPriceFormat.format(amount)}` : money(amount);
        if (price.format === 'openrouter') {
            const rates = Object.values(price.rates || {}).filter(Number.isFinite);
            if (!rates.length) return multiplier === 0 ? '免费' : '按实际用量计费';
            return `${format(Math.min(...rates) * multiplier)}/秒起`;
        }
        if (price.format === 'per' || price.format === 'token') {
            const amount = numeric(price.input) * multiplier;
            return price.format === 'per'
                ? `${format(creditsToYuan(Math.ceil(amount / CNY_PER_MILLION_CREDITS * 1000000)))}/次`
                : `${format(amount)}/M tokens`;
        }
        const columns = priceColumns(price);
        const summary = field => {
            const amounts = columns.map(column => numeric(column.price?.[field]) * column.factor * multiplier);
            return format(Math.min(...amounts));
        };
        return `${summary('input')} / Input\u2002\u2002${summary('output')} / Output`;
    }
    function renderPriceTable(price, content, site = false) {
        content.replaceChildren();
        if (!priceFormats.has(price?.format)) {
            content.append(node('p', 'price-note', '价格未配置'));
            return;
        }
        const currency = !site && price.dollar === true ? '$' : '¥';
        const unit = price.format === 'per' ? `${currency}/次` : price.format === 'openrouter' ? `${currency}/秒` : `${currency}/M tokens`;
        const multiplier = priceMultiplier(price);
        const columns = priceColumns(price);
        const hasHourlyCache = columns.some(column => Number.isFinite(column.price?.makecache_1h));
        let fields = [['input', '输入'], ['output', '输出'], ['cache', '缓存读取'], ['makecache', '缓存写入']];
        let note = '';
        if (price.format === 'per' || price.format === 'token') {
            fields = [['input', price.format === 'per' ? '每次调用' : '总 Token']];
        } else if (price.format === 'openrouter') {
            fields = Object.keys(price.rates || {}).map(resolution => [resolution, resolution]);
            if (!fields.length) note = multiplier === 0 ? '免费' : '按实际用量计费';
        } else {
            if (hasHourlyCache) {
                fields[3] = ['makecache', '缓存写入（5 分钟）'];
                fields.push(['makecache_1h', '缓存写入（1 小时）']);
            }
            fields.push(['websearch', '联网搜索']);
            fields.push(['imageinput', '图片输入'], ['imageoutput', '图片输出']);
            if (price.format === 'deepseek') note = '北京时间周一至周五 9:00–12:00、14:00–18:00 为高峰时段，价格翻倍。';
        }
        const table = node('table', 'official-price-table');
        table.classList.toggle('tiered-price-table', columns.length > 1);
        table.setAttribute('aria-label', `${site ? '本站价格' : '官方定价'}，${currency === '$' ? '美元' : '人民币'}`);
        if (columns.length > 1) {
            const head = node('thead');
            const row = node('tr');
            const label = node('th', '', price.format === 'lengthdouble' ? '总输入' : '计费项');
            label.scope = 'col';
            row.append(label);
            columns.forEach(column => {
                const cell = node('th', '', column.label);
                cell.scope = 'col';
                row.append(cell);
            });
            head.append(row);
            table.append(head);
        }
        const body = node('tbody');
        fields.forEach(([field, label]) => {
            if ((field.startsWith('makecache') || field.startsWith('image') || field === 'websearch') && !columns.some(column => Object.hasOwn(column.price || {}, field))) return;
            const fieldUnit = field === 'websearch' ? `${currency}/次` : unit;
            const row = node('tr');
            const heading = node('th', '', label);
            heading.scope = 'row';
            row.append(heading);
            const amounts = columns.map(column => {
                let value = column.price?.[field];
                if (field === 'makecache_1h' && !Number.isFinite(value)) value = numeric(column.price?.makecache);
                return site ? numeric(value) * column.factor * multiplier
                    : typeof value === 'number' ? value * column.factor * multiplier : NaN;
            });
            const sharedPrice = amounts.length > 1 && Number.isFinite(amounts[0]) && amounts[0] >= 0 &&
                amounts.every(amount => amount === amounts[0]);
            (sharedPrice ? amounts.slice(0, 1) : amounts).forEach(amount => {
                const cell = node('td');
                if (sharedPrice) cell.colSpan = columns.length;
                if (Number.isFinite(amount) && amount >= 0) {
                    const price = node('span', 'price-inline');
                    price.append(node('span', '', officialPriceFormat.format(amount)), node('span', 'price-value-unit', fieldUnit));
                    cell.append(price);
                } else cell.textContent = '—';
                row.append(cell);
            });
            body.append(row);
        });
        table.append(body);
        content.append(table);
        if (note) content.append(node('p', 'price-note', note));
    }
    function updateSitePrice() {
        if (!pricePopoverTarget) return;
        const config = state.models?.model?.[pricePopoverTarget.dataset.model];
        const select = pricePopoverTarget.closest('.provider-row')?.querySelector('.provider-select');
        if (!config || !select) return hidePricePopover();
        const showPrice = select.value && select.value !== 'ban';
        $('sitePriceTitle').closest('section').hidden = !showPrice;
        if (!showPrice) return;
        const price = modelProviderPrice(config, select.value);
        const itemized = priceFormats.has(price.format) && price.format !== 'per' && price.format !== 'token';
        $('sitePriceProvider').textContent = `Provider · ${select.value}`;
        $('sitePriceValue').textContent = providerPrice(price);
        $('sitePriceValue').hidden = itemized;
        $('sitePriceContent').hidden = !itemized;
        $('sitePriceContent').replaceChildren();
        if (itemized) renderPriceTable(price, $('sitePriceContent'), true);
        $('sitePriceBasis').textContent = price.format === 'per' ? '按次计费，金额单位为人民币。'
            : price.format === 'token' ? '按输入与输出的总 Token 数计费。' : '';
        $('sitePriceBasis').hidden = !$('sitePriceBasis').textContent;
    }
    function hidePricePopover() {
        clearTimeout(pricePopoverTimer);
        $('pricePopover').hidden = true;
        pricePopoverTarget?.setAttribute('aria-expanded', 'false');
        pricePopoverTarget = null;
        pricePopoverPinned = false;
    }
    function closePricePopover() {
        // Restore keyboard focus before hiding, so focus does not reopen the panel.
        if ($('pricePopover').contains(document.activeElement)) pricePopoverTarget?.focus({preventScroll: true});
        hidePricePopover();
    }
    function scheduleHidePricePopover() {
        clearTimeout(pricePopoverTimer);
        pricePopoverTimer = setTimeout(() => {
            if (pricePopoverPinned || pricePopoverTarget?.matches(':hover, :focus-visible') ||
                $('pricePopover').matches(':hover, :focus-within')) return;
            hidePricePopover();
        }, 180);
    }
    function showPricePopover(target) {
        const config = state.models?.model?.[target.dataset.model];
        if (!priceFormats.has(config?.price?.format)) return;
        clearTimeout(pricePopoverTimer);
        if (pricePopoverTarget !== target) hidePricePopover();
        hideTokenDetail();
        hideModelLog();
        pricePopoverTarget = target;
        target.setAttribute('aria-expanded', 'true');
        $('pricePopoverTitle').textContent = target.dataset.model;
        updateSitePrice();
        renderPriceTable(config.price, $('officialPriceContent'));
        const popover = $('pricePopover');
        popover.hidden = false;
        const anchor = target.getBoundingClientRect();
        const bounds = popover.getBoundingClientRect();
        const margin = 12;
        const gap = 8;
        const below = anchor.bottom + gap;
        const above = anchor.top - bounds.height - gap;
        const top = below + bounds.height <= innerHeight - margin ? below : above >= margin ? above : below;
        popover.style.left = `${Math.max(margin, Math.min(anchor.left, innerWidth - bounds.width - margin))}px`;
        popover.style.top = `${Math.max(margin, Math.min(top, innerHeight - bounds.height - margin))}px`;
    }
    function createPriceButton(name) {
        const button = node('button', 'model-price-button', '详情');
        button.type = 'button';
        button.dataset.model = name;
        button.setAttribute('aria-label', `查看 ${name} 的本站价格与官方定价详情`);
        button.setAttribute('aria-haspopup', 'dialog');
        button.setAttribute('aria-controls', 'pricePopover');
        button.setAttribute('aria-expanded', 'false');
        button.addEventListener('pointerenter', event => { if (event.pointerType === 'mouse') showPricePopover(button); });
        button.addEventListener('pointerleave', scheduleHidePricePopover);
        button.addEventListener('focus', () => { if (button.matches(':focus-visible')) showPricePopover(button); });
        button.addEventListener('blur', scheduleHidePricePopover);
        button.addEventListener('click', () => {
            if (pricePopoverTarget === button && pricePopoverPinned) return hidePricePopover();
            showPricePopover(button);
            pricePopoverPinned = true;
        });
        button.addEventListener('keydown', event => {
            if (event.key === 'ArrowDown' || (event.key === 'Tab' && !event.shiftKey && pricePopoverTarget === button)) {
                event.preventDefault();
                showPricePopover(button);
                pricePopoverPinned = true;
                $('closePricePopover').focus({preventScroll: true});
            }
        });
        return button;
    }
    function hideModelLog() {
        clearTimeout(modelLogTooltipTimer);
        $('modelLogTooltip').hidden = true;
        modelLogTooltipTarget?.removeAttribute('aria-describedby');
        modelLogTooltipTarget = null;
    }
    function scheduleHideModelLog() {
        clearTimeout(modelLogTooltipTimer);
        modelLogTooltipTimer = setTimeout(() => {
            if (!modelLogTooltipTarget?.matches(':hover, :focus-visible') && !$('modelLogTooltip').matches(':hover')) hideModelLog();
        }, 180);
    }
    function showModelLog(target, log) {
        hideModelLog();
        hidePricePopover();
        modelLogTooltipTarget = target;
        target.setAttribute('aria-describedby', 'modelLogTooltip');
        const tooltip = $('modelLogTooltip');
        tooltip.textContent = log;
        tooltip.hidden = false;
        const anchor = target.getBoundingClientRect();
        const bounds = tooltip.getBoundingClientRect();
        const margin = 12;
        const gap = 8;
        const top = anchor.top - bounds.height - gap;
        tooltip.style.left = `${Math.max(margin, Math.min(anchor.right - bounds.width, innerWidth - bounds.width - margin))}px`;
        tooltip.style.top = `${Math.max(margin, Math.min(top >= margin ? top : anchor.bottom + gap, innerHeight - bounds.height - margin))}px`;
    }
    function createModelLogButton(name, log) {
        const button = node('button', 'model-log-button');
        button.type = 'button';
        button.setAttribute('aria-label', `查看 ${name} 的模型说明`);
        const icon = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
        icon.classList.add('model-log-icon');
        icon.setAttribute('aria-hidden', 'true');
        const shape = document.createElementNS('http://www.w3.org/2000/svg', 'use');
        shape.setAttribute('href', '#i-alert-triangle');
        icon.append(shape);
        button.append(icon);
        button.addEventListener('pointerenter', event => { if (event.pointerType === 'mouse') showModelLog(button, log); });
        button.addEventListener('pointerleave', scheduleHideModelLog);
        button.addEventListener('focus', () => { if (button.matches(':focus-visible')) showModelLog(button, log); });
        button.addEventListener('blur', scheduleHideModelLog);
        button.addEventListener('click', () => showModelLog(button, log));
        return button;
    }
    function supportsModelType(config, type) {
        return Array.isArray(config?.format) && config.format.some(format => type === 'text'
            ? ['completions', 'responses', 'claude', 'gemini'].includes(format) : format === type);
    }
    function syncProviderSelect(select) {
        const trigger = select.parentElement.querySelector('.provider-select-trigger');
        const option = select.selectedOptions[0];
        trigger.textContent = option?.dataset.price ? `${option.value} · ${option.dataset.price}`
            : option?.textContent || findAccountKey(select.dataset.key)?.providers?.[select.dataset.model] || '';
        if (option?.dataset.ratio) trigger.append(node('span', 'provider-price-ratio', ` (x${option.dataset.ratio})`));
        trigger.disabled = select.disabled;
    }
    function hideProviderOptions() {
        const trigger = providerPickerSelect?.parentElement.querySelector('.provider-select-trigger');
        trigger?.setAttribute('aria-expanded', 'false');
        trigger?.removeAttribute('aria-activedescendant');
        $('providerOptions').hidden = true;
        providerPickerSelect = null;
        providerPickerIndex = -1;
        providerSearch = '';
    }
    function activateProviderOption(index) {
        if (!providerPickerSelect) return;
        const panel = $('providerOptions');
        providerPickerIndex = Math.max(0, Math.min(index, panel.children.length - 1));
        [...panel.children].forEach((option, i) => option.classList.toggle('is-active', i === providerPickerIndex));
        const option = panel.children[providerPickerIndex];
        providerPickerSelect.parentElement.querySelector('.provider-select-trigger').setAttribute('aria-activedescendant', option.id);
        if (option.offsetTop < panel.scrollTop) panel.scrollTop = option.offsetTop;
        else if (option.offsetTop + option.offsetHeight > panel.scrollTop + panel.clientHeight) {
            panel.scrollTop = option.offsetTop + option.offsetHeight - panel.clientHeight;
        }
    }
    function showProviderOptions(select) {
        if (select.disabled || !select.options.length) return;
        hideProviderOptions();
        hidePricePopover();
        hideModelLog();
        providerPickerSelect = select;
        const trigger = select.parentElement.querySelector('.provider-select-trigger');
        const panel = $('providerOptions');
        panel.replaceChildren();
        panel.setAttribute('aria-label', select.getAttribute('aria-label'));
        [...select.options].forEach((option, index) => {
            const item = node('div', 'provider-option');
            item.id = `provider-option-${index}`;
            item.dataset.index = String(index);
            item.setAttribute('role', 'option');
            item.setAttribute('aria-selected', String(option.selected));
            item.title = option.textContent;
            const content = node('span', 'provider-option-content');
            content.append(node('span', 'provider-option-name', option.dataset.price ? option.value : option.textContent));
            if (option.dataset.price) {
                const price = node('span', 'provider-option-price', `· ${option.dataset.price}`);
                if (option.dataset.ratio) price.append(node('span', 'provider-price-ratio', ` (x${option.dataset.ratio})`));
                content.append(price);
            }
            const check = node('span', 'provider-option-check', '✓');
            check.setAttribute('aria-hidden', 'true');
            item.append(content, check);
            panel.append(item);
        });
        const anchor = trigger.getBoundingClientRect();
        const margin = 12;
        const gap = 6;
        const below = innerHeight - anchor.bottom - margin - gap;
        const above = anchor.top - margin - gap;
        const openAbove = below < Math.min(320, select.options.length * 47 + 11) && above > below;
        const width = Math.min(Math.max(anchor.width, 280), innerWidth - margin * 2);
        panel.style.width = `${width}px`;
        panel.style.maxHeight = `${Math.max(0, Math.min(320, openAbove ? above : below))}px`;
        panel.style.left = `${Math.max(margin, Math.min(anchor.left, innerWidth - width - margin))}px`;
        panel.hidden = false;
        panel.style.top = `${openAbove ? anchor.top - gap - panel.offsetHeight : anchor.bottom + gap}px`;
        trigger.setAttribute('aria-expanded', 'true');
        activateProviderOption(select.selectedIndex);
    }
    function chooseProviderOption(index) {
        const select = providerPickerSelect;
        if (!select || select.disabled || !select.options[index]) return;
        const changed = select.selectedIndex !== index;
        select.selectedIndex = index;
        hideProviderOptions();
        syncProviderSelect(select);
        if (changed) select.dispatchEvent(new Event('change', {bubbles: true}));
    }
    function createProviderPicker(select) {
        const picker = node('div', 'provider-picker');
        const trigger = node('button', 'provider-select-trigger');
        trigger.type = 'button';
        trigger.setAttribute('role', 'combobox');
        trigger.setAttribute('aria-label', select.getAttribute('aria-label'));
        trigger.setAttribute('aria-haspopup', 'listbox');
        trigger.setAttribute('aria-controls', 'providerOptions');
        trigger.setAttribute('aria-expanded', 'false');
        select.hidden = true;
        picker.append(select, trigger);
        syncProviderSelect(select);
        trigger.addEventListener('click', () => providerPickerSelect === select ? hideProviderOptions() : showProviderOptions(select));
        trigger.addEventListener('blur', hideProviderOptions);
        trigger.addEventListener('keydown', event => {
            if (event.key === 'Tab') return hideProviderOptions();
            if (event.key === 'Escape') {
                if (providerPickerSelect !== select) return;
                event.preventDefault();
                return hideProviderOptions();
            }
            if (['ArrowDown', 'ArrowUp', 'Home', 'End', 'Enter', ' '].includes(event.key)) {
                event.preventDefault();
                const open = providerPickerSelect === select;
                if (!open) showProviderOptions(select);
                if (open && (event.key === 'Enter' || event.key === ' ')) return chooseProviderOption(providerPickerIndex);
                if (event.key === 'Home') activateProviderOption(0);
                else if (event.key === 'End') activateProviderOption(select.options.length - 1);
                else if (open && event.key === 'ArrowDown') activateProviderOption(providerPickerIndex + 1);
                else if (open && event.key === 'ArrowUp') activateProviderOption(providerPickerIndex - 1);
                return;
            }
            if (event.key.length !== 1 || event.ctrlKey || event.altKey || event.metaKey || event.isComposing) return;
            event.preventDefault();
            if (providerPickerSelect !== select) showProviderOptions(select);
            const now = Date.now();
            providerSearch = now - providerSearchTime < 700 ? providerSearch + event.key.toLocaleLowerCase() : event.key.toLocaleLowerCase();
            providerSearchTime = now;
            const repeated = [...providerSearch].every(char => char === providerSearch[0]);
            const query = repeated ? providerSearch[0] : providerSearch;
            const start = providerPickerIndex + (repeated ? 1 : 0);
            for (let i = 0; i < select.options.length; i++) {
                const index = (start + i) % select.options.length;
                if (select.options[index].value.toLocaleLowerCase().startsWith(query)) {
                    activateProviderOption(index);
                    break;
                }
            }
        });
        return picker;
    }
    function renderProviders() {
        hideProviderOptions();
        hidePricePopover();
        hideModelLog();
        state.stabilityRequest++;
        const plazas = $('modelPlazas');
        plazas.replaceChildren();
        if (state.page !== 'models') return;
        $('modelCount').textContent = '—';
        const types = ['text', 'image', 'video'];
        for (const type of types) $(`${type}ModelCount`).textContent = '0';
        if (state.accountStatus === 'login') return showMessage('providerState', '登录后选择模型的 Provider。', {login: true});
        if (state.accountStatus === 'error') return showMessage('providerState', '账户信息加载失败，暂时无法选择 Provider。', {error: true, retry: loadAccount});
        if (state.modelStatus === 'error') return showMessage('providerState', state.modelError, {error: true, retry: loadModels});
        if (state.accountStatus !== 'ready' || state.modelStatus !== 'ready') return showMessage('providerState', '正在加载模型…', {loading: true});
        const keyIndex = state.modelIndex;
        const keyObj = accountKeys()[keyIndex];
        if (!keyObj) return showMessage('providerState', accountKeys().length ? '该 API Key 不存在，请从左侧重新选择模型广场。' : '先在 API Key 页新建 API Key，再为它选择渠道。');
        const dollar2cny = numeric(state.models.dollar2cny);
        const exchangeText = dollar2cny > 0 ? `实时汇率(1$=${dollar2cny}¥)` : '实时汇率暂不可用';
        const models = Object.entries(state.models.model || {}).map(([name, config]) => ({
            name, config, providers: availableProviders(config), owner: (typeof config?.owner === 'string' && config.owner.trim()) || '其他'
        })).filter(item => item.providers.length || keyObj.providers?.[item.name]);
        const ownerFilter = $('modelOwner');
        const selectedOwner = ownerFilter.value;
        const owners = new Set(models.map(item => item.owner));
        ownerFilter.replaceChildren(new Option('全部厂商', ''), ...Array.from(owners, owner => new Option(owner, owner)));
        if (owners.has(selectedOwner)) ownerFilter.value = selectedOwner;
        const entries = ownerFilter.value ? models.filter(item => item.owner === ownerFilter.value) : models;
        for (const type of types) $(`${type}ModelCount`).textContent = String(entries.filter(item => supportsModelType(item.config, type)).length);
        $('modelCount').textContent = String(entries.length);
        const query = $('modelSearch').value.trim().toLocaleLowerCase();
        const visible = entries.filter(item => supportsModelType(item.config, state.modelType) && item.name.toLocaleLowerCase().includes(query));
        if (!visible.length) {
            showMessage('providerState', query || ownerFilter.value ? '没有找到匹配的模型，试试其他筛选条件。' : '暂无可用的模型。');
        } else {
            $('providerState').hidden = true;
            const panel = node('section', 'panel provider-panel plaza-panel');
            panel.setAttribute('aria-label', `API Key${keyIndex + 1}`);
            const heading = node('div', 'panel-heading provider-heading');
            const titleBox = node('div');
            const title = node('h2', '', `API Key${keyIndex + 1} `);
            title.append(node('span', 'count-badge', String(visible.length)));
            const keyLabel = keyObj.name ? `「${keyObj.name}」` : '该 Key ';
            titleBox.append(title, node('p', '', `${keyLabel}调用以下渠道选择`));
            heading.append(titleBox);
            panel.append(heading);
            const table = node('div', 'provider-table');
            const tableHead = node('div', 'provider-table-heading');
            tableHead.setAttribute('aria-hidden', 'true');
            const mid = node('span', '', 'Provider · 本站单价（¥） · ');
            mid.append(node('span', 'provider-exchange-rate', exchangeText));
            tableHead.append(node('span', '', '模型'), mid, node('span', '', '近 24h 成功率'), node('span', '', '平均延迟 / TPS'));
            const mobileExchange = node('div', 'provider-mobile-exchange');
            mobileExchange.append(node('span', 'provider-exchange-rate', exchangeText));
            const rows = node('div', 'provider-rows');
            table.append(tableHead, mobileExchange, rows);
            panel.append(table);
            const footer = node('div', 'provider-footer');
            const status = node('span', 'provider-status', '切换 Provider 后，下次调用生效。');
            status.setAttribute('role', 'status');
            footer.append(status);
            panel.append(footer);
            visible.forEach(({name, config, providers}) => {
                const row = node('div', 'provider-row');
                const info = node('div', 'model-info');
                const label = node(state.modelType === 'video' ? 'a' : 'span', 'model-name', name);
                if (state.modelType === 'video') label.href = `/video/?model=${encodeURIComponent(name)}`;
                info.append(label);
                if (typeof config.log === 'string' && config.log.trim()) info.append(createModelLogButton(name, config.log));
                if (priceFormats.has(config.price?.format)) info.append(createPriceButton(name));
                const select = node('select', 'provider-select');
                select.dataset.model = name;
                select.dataset.key = keyObj.key;
                select.setAttribute('aria-label', `${name} Provider（apikey${keyIndex + 1}）`);
                providers.forEach(id => {
                    const provider = modelProviderPrice(config, id);
                    const price = providerPrice(provider, true);
                    const ratio = officialPriceRatio(config.price, provider);
                    const ratioText = ratio === null ? '' : String(Number(ratio.toPrecision(3)));
                    const option = node('option', '', `${id} · ${price}${ratioText ? ` (x${ratioText})` : ''}`);
                    option.value = id;
                    option.dataset.price = price;
                    option.dataset.ratio = ratioText;
                    select.append(option);
                });
                select.add(new Option('禁止调用', 'ban'));
                select.value = keyObj.providers?.[name] || providers[0] || '';
                select.disabled = state.saving;
                select.addEventListener('change', () => saveProvider(name, select));
                row.append(info, createProviderPicker(select));
                rows.append(row);
                if (select.value === 'ban') return;
                const stability = node('div', 'provider-stability');
                const bars = node('div', 'stability-bars');
                for (let i = 0; i < 12; i++) {
                    const bar = node('span', 'stability-bar');
                    bar.title = '暂无统计数据';
                    bars.append(bar);
                }
                const axis = node('div', 'stability-axis');
                axis.append(node('span', '', '24h 前'), node('span', '', '现在'));
                stability.append(bars, axis);
                const performance = node('dl', 'provider-performance');
                [['延迟 (s)', 'provider-latency'], ['TPS', 'provider-tps']].forEach(([perfTitle, className]) => {
                    const item = node('div');
                    item.append(node('dt', '', perfTitle), node('dd', className, '—'));
                    performance.append(item);
                });
                row.append(stability, performance);
            });
            plazas.append(panel);
            loadStability();
        }
    }
    function setSaving(value) {
        state.saving = value;
        updateRefresh();
        $('logoutButton').disabled = value;
        updateKeyButtons();
        $('confirmDelete').disabled = value;
        $('saveKeyLimit').disabled = $('removeKeyLimit').disabled = value;
        if (value) hideProviderOptions();
        document.querySelectorAll('.provider-select').forEach(select => {
            select.disabled = value || !select.options.length;
            syncProviderSelect(select);
        });
    }
    async function saveProvider(model, select) {
        if (state.saving) return;
        const selected = select.value;
        const keyStr = select.dataset.key;
        const trigger = select.parentElement.querySelector('.provider-select-trigger');
        const restoreFocus = document.activeElement === trigger;
        const statusEl = select.closest('.provider-panel')?.querySelector('.provider-status') || document.querySelector('.provider-status');
        updateSitePrice();
        setSaving(true);
        statusEl?.classList.remove('error-text');
        if (statusEl) statusEl.textContent = `正在保存 ${model}…`;
        try {
            const data = normalizeAccountData(await api('/api/gpt5_apikey', {change_provider: {apikey: keyStr, model, provider: selected}}));
            if (state.accountStatus !== 'ready') return;
            if (!validAccountData(data)) throw new Error('服务器返回的账户数据异常。');
            state.account.keys = data.keys;
            renderModelNav();
            const saved = data.keys.find(item => item.key === keyStr)?.providers?.[model];
            if (saved !== selected) throw new Error('Provider 未保存，请重试');
            toast('Provider 已保存');
            renderProviders();
            // renderProviders 会重建面板，需写入新的状态元素
            const current = [...document.querySelectorAll('.provider-select')].find(item => item.dataset.key === keyStr);
            const newStatus = current?.closest('.provider-panel').querySelector('.provider-status');
            if (newStatus) newStatus.textContent = selected === 'ban' ? `${model} 已禁止调用` : `${model} 已切换至 ${selected}`;
        } catch (error) {
            if (error.auth) expireSession();
            select.value = findAccountKey(keyStr)?.providers?.[model] || select.options[0]?.value || '';
            syncProviderSelect(select);
            updateSitePrice();
            statusEl?.classList.add('error-text');
            if (statusEl) statusEl.textContent = `保存失败：${error.message}`;
            toast(`保存失败：${error.message}`, true);
        } finally {
            setSaving(false);
            if (restoreFocus && (document.activeElement === document.body || document.activeElement === trigger)) {
                const current = [...document.querySelectorAll('.provider-select')].find(item => item.dataset.model === model && item.dataset.key === keyStr);
                current?.parentElement.querySelector('.provider-select-trigger').focus({preventScroll: true});
            }
        }
    }
    async function loadStability() {
        const id = ++state.stabilityRequest;
        const rows = [...document.querySelectorAll('.provider-row')].map(row => {
            const select = row.querySelector('select');
            return {row, key: select.value && select.value !== 'ban' && `${select.dataset.model}_${select.value}`};
        }).filter(item => item.key);
        if (!rows.length) return;
        rows.forEach(({row}) => {
            row.querySelectorAll('.stability-bar').forEach(bar => {
                bar.className = 'stability-bar pending';
                bar.style.height = '100%';
                bar.title = '正在加载统计数据';
            });
            row.querySelector('.provider-latency').textContent = '—';
            row.querySelector('.provider-tps').textContent = '—';
        });
        try {
            const data = await api('/api/gpt5_askstable', [...new Set(rows.map(item => item.key))]);
            if (id !== state.stabilityRequest) return;
            rows.forEach(({row, key}) => renderStability(row, data[key]));
        } catch (error) {
            if (id !== state.stabilityRequest) return;
            if (error.auth) return expireSession();
            rows.forEach(({row}) => row.querySelectorAll('.stability-bar').forEach(bar => { bar.title = '统计数据加载失败'; }));
            const statusEl = document.querySelector('.provider-status');
            statusEl?.classList.add('error-text');
            if (statusEl) statusEl.textContent = '稳定性数据加载失败，可点击刷新数据重试。';
        }
    }
    function renderStability(row, raw) {
        const values = raw?.buckets || [];
        const now = Math.floor(Date.now() / STABILITY_BUCKET_MS);
        row.querySelectorAll('.stability-bar').forEach((bar, group) => {
            let stable = 0, total = 0;
            for (let offset = 0; offset < 8; offset++) {
                const bucket = now - 95 + group * 8 + offset;
                const index = ((bucket % STABILITY_BUCKETS) + STABILITY_BUCKETS) % STABILITY_BUCKETS;
                stable += numeric(values[index * 2]);
                total += numeric(values[index * 2 + 1]);
            }
            const rate = total ? Math.min(100, stable / total * 100) : 100;
            bar.style.height = total && rate === 0 ? '2px' : `${rate}%`;
            bar.className = `stability-bar${total ? rate < 20 ? ' bad' : rate < 50 ? ' warn' : ' good' : ''}`;
            bar.title = `成功率 ${rate === 100 ? '100' : rate.toFixed(1)}%`;
        });
        const average = (total, count) => numeric(count) ? Number((numeric(total) / numeric(count)).toFixed(2)).toString() : '—';
        row.querySelector('.provider-latency').textContent = average(raw?.latency, raw?.latency_n);
        row.querySelector('.provider-tps').textContent = average(raw?.alltime_tokens, raw?.alltime);
    }

    async function copyValue(id, label) {
        const input = $(id);
        if (!input.value) return;
        try {
            if (!navigator.clipboard?.writeText) throw new Error('clipboard unavailable');
            await navigator.clipboard.writeText(input.value);
        } catch (_) {
            const type = input.type;
            const active = document.activeElement;
            try {
                input.type = 'text';
                input.select();
                if (!document.execCommand('copy')) throw new Error('copy failed');
            } catch (_) {
                toast('复制失败，请手动选择并复制。', true);
                return;
            } finally {
                input.type = type;
                input.setSelectionRange(0, 0);
                active?.focus();
            }
        }
        toast(`${label} 已复制`);
    }
    async function createKey() {
        if (state.saving || state.accountStatus !== 'ready') return;
        setSaving(true);
        try {
            const data = normalizeAccountData(await api('/api/gpt5_apikey', {create: true}));
            if (!validAccountData(data)) throw new Error('服务器返回的账户数据异常。');
            if (state.accountStatus !== 'ready') return;
            state.account.keys = data.keys;
            renderAccount();
            renderProviders();
            toast('API Key 已创建');
        } catch (error) {
            if (error.auth) expireSession();
            toast(`创建失败：${error.message}`, true);
        } finally {
            setSaving(false);
        }
    }
    async function renameKey(keyStr, input) {
        if (state.saving || state.accountStatus !== 'ready') return;
        const name = input.value;
        setSaving(true);
        try {
            const data = normalizeAccountData(await api('/api/gpt5_apikey', {key: keyStr, name}));
            if (!validAccountData(data)) throw new Error('服务器返回的账户数据异常。');
            if (state.accountStatus !== 'ready') return;
            state.account.keys = data.keys;
            renderModelNav();
            renderProviders();
            toast('备注已保存');
        } catch (error) {
            if (error.auth) expireSession();
            input.value = findAccountKey(keyStr)?.name || '';
            toast(`保存失败：${error.message}`, true);
        } finally {
            setSaving(false);
        }
    }
    function openDeleteDialog(keyStr, label) {
        $('deleteTitle').textContent = `删除 ${label}`;
        $('deleteError').hidden = true;
        $('confirmDelete').onclick = () => deleteKey(keyStr, label);
        $('deleteDialog').showModal();
    }
    async function deleteKey(keyStr, label) {
        if (state.saving || state.accountStatus !== 'ready') return;
        setSaving(true);
        $('deleteError').hidden = true;
        $('confirmDelete').textContent = '正在删除…';
        try {
            const data = normalizeAccountData(await api('/api/gpt5_apikey', {delete_key: keyStr}));
            if (!validAccountData(data)) throw new Error('服务器返回的账户数据异常。');
            if (state.accountStatus !== 'ready') return;
            state.account.keys = data.keys;
            $('deleteDialog').close();
            renderAccount();
            renderProviders();
            toast(`${label}已删除。`);
        } catch (error) {
            if (error.auth) {
                expireSession();
                $('deleteDialog').close();
            } else {
                $('deleteError').textContent = error.message;
                $('deleteError').hidden = false;
            }
        } finally {
            setSaving(false);
            $('confirmDelete').textContent = '确认删除';
        }
    }

    function updateLogLoading() {
        logObserver.disconnect();
        if (!state.logs.length) {
            $('logLoadState').hidden = true;
            return;
        }
        if (state.logError) {
            showMessage('logLoadState', state.logError, {error: true, retry: () => loadLogs(true)});
        } else {
            showMessage('logLoadState', state.logLoading ? '正在加载更多记录…' : state.logStart >= 0 ? '继续向下滚动加载更多' : '已加载全部记录', {loading: state.logLoading});
            if (state.logStart >= 0 && !state.logLoading) {
                logObserver.observe($('logLoadState'));
            }
        }
    }
    async function loadLogs(append = false) {
        if (state.logLoading || state.accountStatus === 'login') return;
        if (append && state.logStart < 0) return;
        const id = ++state.logRequest;
        const start = append ? state.logStart : -1;
        const limit = append ? Math.min(state.logLimit + 100, 500) : 100;
        state.logLoading = true;
        state.logError = '';
        if (!append) {
            hideTokenDetail();
            state.logs = [];
            state.logLoaded = false;
            state.logStart = -1;
            $('logRows').replaceChildren();
            $('exportLogs').disabled = true;
            $('logTable').hidden = true;
            $('recordSummary').textContent = '正在加载 API 调用记录';
            showMessage('historyState', '正在加载调用日志…', {loading: true});
        }
        updateLogLoading();
        await busy(async () => {
            try {
                const data = await api('/api/gpt5_log_list', {start, limit});
                if (id !== state.logRequest) return;
                state.logStart = data.end;
                state.logLimit = limit;
                state.logs.push(...data.item);
                state.logLoaded = true;
                if (!state.logs.length) {
                    $('recordSummary').textContent = '还没有 API 调用记录';
                    showMessage('historyState', '暂无调用记录。完成一次 API 请求后，可在这里查看。');
                } else {
                    renderLogs(data.item);
                    $('recordSummary').textContent = `已加载 ${tokens(state.logs.length)} 条记录`;
                    $('historyState').hidden = true;
                    $('logTable').hidden = false;
                    if (!append) $('logTable').scrollLeft = 0;
                    $('exportLogs').disabled = false;
                }
                updated();
            } catch (error) {
                if (id !== state.logRequest) return;
                if (error.auth) return expireSession();
                if (append) {
                    state.logError = error.message;
                } else {
                    $('recordSummary').textContent = '调用记录加载失败';
                    showMessage('historyState', error.message, {error: true, retry: () => loadLogs()});
                }
            } finally {
                if (id === state.logRequest || state.accountStatus === 'login') {
                    state.logLoading = false;
                    updateLogLoading();
                }
            }
        });
    }
    function renderRechargeLog(body, log) {
        const row = node('tr');
        const time = node('td');
        const [day, hour] = timeParts(log.time);
        time.append(node('span', 'log-date', day), ' ', node('span', 'log-time', hour));
        const model = node('td');
        model.append(node('span', 'log-model', '卡密充值'), node('span', 'log-provider', ' / 账户充值'));
        row.append(time, model, node('td', 'log-key', '—'), node('td', 'muted', '—'), node('td', 'muted', '—'), node('td', 'muted', '—'),
            node('td', 'muted', '—'), node('td', 'muted', '—'), node('td', 'charged increase', logCharge(log)),
            node('td', 'log-info', logInfo(log) || '—'));
        body.append(row);
    }
    function renderLogs(logs) {
        const body = $('logRows');
        logs.forEach(log => {
            if (isRecharge(log)) return renderRechargeLog(body, log);
            const row = node('tr');
            const time = node('td');
            const [day, hour] = timeParts(log.time);
            time.append(node('span', 'log-date', day), ' ', node('span', 'log-time', hour));
            const model = node('td');
            const name = node('span', 'log-model', log.model || '—');
            name.title = log.model || '';
            model.append(name, node('span', 'log-provider', ` / ${providerName(log)}`));
            const usage = node('td');
            const button = node('button', 'token-button', tokens(log.used_tokens));
            button.type = 'button';
            button.setAttribute('aria-label', `查看 ${log.model || '请求'} 的 Token${isPerRequest(log) ? '' : ' 与费用'}明细`);
            button.addEventListener('mouseenter', () => showTokenDetail(button, log));
            button.addEventListener('mouseleave', scheduleHideTokenDetail);
            button.addEventListener('focus', () => showTokenDetail(button, log));
            button.addEventListener('blur', scheduleHideTokenDetail);
            usage.append(button);
            const first = node('td', '', duration(log.first, true));
            const total = node('td', '', duration(log.total));
            const info = node('td', 'log-info');
            const message = logInfo(log);
            if (message) {
                const detail = node('details', 'log-info-detail');
                const summary = node('summary', '', '查看');
                summary.setAttribute('aria-label', `查看 ${log.model || '请求'} 的附加信息`);
                detail.append(summary, node('pre', '', message));
                info.append(detail);
            } else {
                info.textContent = '—';
            }
            row.append(time, model, node('td', 'log-key', logApiKey(log)), usage, first, total, node('td', '', tps(log)),
                node('td', '', logPrice(log)), node('td', 'charged', logCharge(log)), info);
            body.append(row);
        });
    }
    function hideTokenDetail() {
        clearTimeout(tokenTooltipTimer);
        $('tokenTooltip').hidden = true;
        tokenTooltipTarget?.removeAttribute('aria-describedby');
        tokenTooltipTarget = null;
    }
    function scheduleHideTokenDetail() {
        clearTimeout(tokenTooltipTimer);
        tokenTooltipTimer = setTimeout(() => {
            if (!tokenTooltipTarget?.matches(':hover, :focus') && !$('tokenTooltip').matches(':hover')) hideTokenDetail();
        }, 120);
    }
    function logCostDetails(log) {
        const formulas = {};
        let total = 0;
        let complete = true;
        const add = (field, expression, count, rate, divisor) => {
            if (!Number.isFinite(rate)) {
                formulas[field] = '单价未记录';
                complete = false;
                return;
            }
            const amount = count * rate / divisor;
            total += amount;
            formulas[field] = `${expression} x ¥${calculationPriceFormat.format(rate)}/${divisor === 1000000 ? 'M tokens' : '次'} = ${money(amount)}`;
        };
        if (Number(log.type) === 2) {
            const input = numeric(log.input), cache = numeric(log.cache), makecache = numeric(log.makecache);
            const expression = `(${tokens(input)} - ${tokens(cache)} - ${tokens(makecache)})`;
            add('input', input < cache + makecache ? `max(${expression}, 0)` : expression,
                Math.max(0, input - cache - makecache), log.inputm, 1000000);
            add('output', tokens(log.output), numeric(log.output), log.outputm, 1000000);
            add('cache', tokens(cache), cache, log.cachem, 1000000);
            const hourlyCache = numeric(log.makecache_1h);
            if (hourlyCache > 0) {
                add('makecache', `(${tokens(makecache)} - ${tokens(hourlyCache)})`, Math.max(0, makecache - hourlyCache), log.makecachem, 1000000);
                const hourlyRate = Number.isFinite(log.makecache_1hm) ? log.makecache_1hm : log.makecachem;
                add('makecache_1h', tokens(hourlyCache), hourlyCache, hourlyRate, 1000000);
            } else {
                add('makecache', tokens(makecache), makecache, log.makecachem, 1000000);
            }
            if (numeric(log.websearch) > 0) add('websearch', tokens(log.websearch), numeric(log.websearch), log.websearchm, 1);
        } else {
            add('used_tokens', tokens(log.used_tokens), numeric(log.used_tokens), logUnitPrice(log), 1000000);
        }
        return {formulas, total: complete ? total : null};
    }
    function showTokenDetail(target, log) {
        hideTokenDetail();
        tokenTooltipTarget = target;
        target.setAttribute('aria-describedby', 'tokenTooltip');
        $('tokenDetailList').replaceChildren();
        const perRequest = isPerRequest(log);
        const itemized = Number(log.type) === 2;
        $('tokenDetailList').classList.toggle('itemized', itemized);
        const details = [['输入', 'input'], ['输出', 'output'],
            ['缓存读取', 'cache'], ['缓存创建', 'makecache'], ['实际 Token', 'used_tokens']];
        const hourlyCache = numeric(log.makecache_1h);
        const splitCache = hourlyCache > 0;
        if (splitCache) {
            details.splice(3, 1, ['缓存创建（普通）', 'makecache'], ['缓存创建（1 小时）', 'makecache_1h']);
        }
        if (numeric(log.websearch) > 0) {
            details.splice(itemized || perRequest ? details.length - 1 : details.length, 0, ['联网搜索（次）', 'websearch']);
        }
        const calculation = perRequest ? null : logCostDetails(log);
        const totalAmount = calculation?.total == null ? '单价未记录' : money(calculation.total);
        details.filter(([, field]) => field !== 'makecache' || numeric(log.makecache) > 0).forEach(([label, field]) => {
            const item = node('div');
            const count = splitCache && field === 'makecache' ? Math.max(0, numeric(log.makecache) - hourlyCache) : log[field];
            item.append(node('dt', '', label), node('dd', '', tokens(count)));
            if (calculation) {
                const formula = node('dd', 'token-cost-formula', calculation.formulas[field] || '');
                if (itemized && field === 'used_tokens') {
                    formula.classList.add('token-cost-summary');
                    formula.append(node('span', '', '计算费用'), node('strong', '', totalAmount));
                }
                item.append(formula);
            }
            $('tokenDetailList').append(item);
        });
        if (itemized && numeric(log.cachereturn_refund) > 0) {
            const refund = node('div');
            const charged = node('dd', 'token-cost-formula token-cost-summary');
            charged.append(node('span', '', '计算费用(补偿)'), node('strong', '', logCharge(log)));
            refund.append(node('dt', '', '缓存补偿'),
                node('dd', '', `-${money(creditsToYuan(log.cachereturn_refund))}`), charged);
            $('tokenDetailList').append(refund);
        }
        if (calculation && !itemized) {
            const total = node('div', 'token-cost-total');
            total.append(node('dt', '', '计算费用'), node('dd', '', totalAmount));
            $('tokenDetailList').append(total);
        }
        const tooltip = $('tokenTooltip');
        tooltip.classList.toggle('usage-only', perRequest);
        tooltip.hidden = false;
        const anchor = target.getBoundingClientRect();
        const bounds = tooltip.getBoundingClientRect();
        const margin = 12;
        const gap = 8;
        const top = anchor.top - bounds.height - gap;
        tooltip.style.left = `${Math.max(margin, Math.min(anchor.right - bounds.width, innerWidth - bounds.width - margin))}px`;
        tooltip.style.top = `${Math.max(margin, Math.min(top >= margin ? top : anchor.bottom + gap, innerHeight - bounds.height - margin))}px`;
    }
    function exportLogs() {
        if (!state.logs.length) return;
        const rows = [['时间', '模型', 'Provider', 'API Key 尾号', '类型', '实际 Token', '输入', '输出', '缓存读取', '缓存创建总量', '其中一小时缓存创建', '联网搜索（次）', '首字(s)', '总耗时(s)', 'TPS', '单价（人民币）', '实际扣费（人民币）', '附加信息']];
        state.logs.forEach(log => rows.push([timeParts(log.time).join(' '), isRecharge(log) ? '卡密充值' : log.model || '', providerName(log), logApiKey(log),
            ['按总 Token 计费', '按次计费', '分项计费', '充值'][log.type] || '未知',
            numeric(log.used_tokens), numeric(log.input), numeric(log.output), numeric(log.cache), numeric(log.makecache), numeric(log.makecache_1h), numeric(log.websearch),
            duration(log.first, true), duration(log.total), tps(log), logPrice(log), logCharge(log), logInfo(log)]));
        const csv = rows.map(row => row.map(value => {
            let text = String(value);
            // Prevent spreadsheet formulas in server-supplied text, including log info.
            if (/^[=+\-@\t\r\n]/.test(text)) text = `'${text}`;
            return `"${text.replaceAll('"', '""')}"`;
        }).join(',')).join('\r\n');
        const url = URL.createObjectURL(new Blob(['\uFEFF', csv], {type: 'text/csv;charset=utf-8;'}));
        const link = node('a');
        link.href = url;
        link.download = 'api-logs.csv';
        document.body.append(link);
        link.click();
        link.remove();
        setTimeout(() => URL.revokeObjectURL(url), 1000);
        toast('已导出已加载的调用日志');
    }

    const mobile = window.matchMedia('(max-width: 960px)');
    function setMenu(open) {
        const visible = open && mobile.matches;
        if (visible) setAccountMenu(false);
        $('sidebar').classList.toggle('open', visible);
        $('sidebar').inert = mobile.matches && !visible;
        $('sidebarBackdrop').hidden = !visible;
        $('menuToggle').setAttribute('aria-expanded', String(visible));
        $('menuToggle').setAttribute('aria-label', visible ? '关闭导航' : '展开导航');
        document.body.style.overflow = visible ? 'hidden' : '';
        if (visible) $('sidebar').querySelector('a').focus();
    }
    function updateNavLink(link) {
        const active = link.dataset.page === state.page && (state.page !== 'models' || link.hash === `#models-${state.modelIndex + 1}`);
        link.classList.toggle('active', active);
        if (active) link.setAttribute('aria-current', 'page');
        else link.removeAttribute('aria-current');
    }
    function renderModelKeyHint() {
        const current = state.page === 'models' && state.accountStatus === 'ready' && accountKeys()[state.modelIndex];
        $('modelKeyHint').textContent = current ? `对应密匙 sk-****${current.key.slice(-4)}` : '';
    }
    function renderModelNav() {
        renderModelKeyHint();
        const template = $('modelNavTemplate');
        document.querySelectorAll('[data-page="models"]').forEach(link => link.remove());
        if (state.accountStatus !== 'ready') return;
        accountKeys().forEach(({name}, index) => {
            const link = template.content.firstElementChild.cloneNode(true);
            link.href = `#models-${index + 1}`;
            link.title = `模型广场 ${index + 1}${name ? ` · ${name}` : ''}`;
            link.querySelector('.model-nav-label').textContent = link.title;
            template.before(link);
            updateNavLink(link);
        });
    }
    function route() {
        hideProviderOptions();
        hideTokenDetail();
        hidePricePopover();
        hideModelLog();
        setAccountMenu(false);
        const requested = location.hash.slice(1);
        const modelRoute = /^models(?:-([1-9]\d*))?$/.exec(requested);
        const page = modelRoute ? 'models' : Object.hasOwn(pages, requested) ? requested : 'overview';
        const modelIndex = Number(modelRoute?.[1] || 1) - 1;
        const changed = state.page !== page || state.modelIndex !== modelIndex;
        state.page = page;
        state.modelIndex = modelIndex;
        const [pageTitle, eyebrow, description] = pages[page];
        const title = page === 'models' ? `${pageTitle} ${modelIndex + 1}` : pageTitle;
        document.title = `${title} · NEUQ Console`;
        $('breadcrumbTitle').textContent = title;
        $('pageTitle').textContent = title;
        renderModelKeyHint();
        $('pageEyebrow').textContent = eyebrow;
        $('pageDescription').textContent = description;
        Object.keys(pages).forEach(key => { $(`${key}Page`).hidden = key !== page; });
        document.querySelectorAll('[data-page]').forEach(updateNavLink);
        if ($('sidebar').contains(document.activeElement) && mobile.matches) $('menuToggle').focus();
        setMenu(false);
        if (page !== 'credentials') document.querySelectorAll('#keyList .api-key-value').forEach(input => {
            input.type = 'password';
            const toggle = input.parentElement.querySelector('.icon-button');
            if (toggle) {
                const label = input.labels[0]?.textContent || 'API Key';
                toggle.title = `显示 ${label}`;
                toggle.setAttribute('aria-label', toggle.title);
                toggle.setAttribute('aria-pressed', 'false');
            }
        });
        if (page === 'wallet') renderWallet();
        if (page === 'invoice' && changed) loadInvoices();
        if (page !== 'invoice' && $('invoiceDialog').open) $('invoiceDialog').close();
        if (page === 'history' && !state.logLoaded && !state.logLoading) loadLogs();
        if (page === 'models' && changed) renderProviders();
        if (page === 'overview' && changed) loadOverviewUsage();
        if (changed) window.scrollTo({top: 0, behavior: 'instant'});
    }
    async function refresh() {
        if (state.pending || state.saving) return;
        if (state.page === 'history') return loadLogs();
        if (state.page === 'invoice') return loadInvoices();
        document.querySelectorAll('.provider-status').forEach(element => {
            element.classList.remove('error-text');
            element.textContent = '切换 Provider 后，下次调用生效。';
        });
        await Promise.allSettled([loadAccount(), loadModels(), loadUser()]);
    }

    $('refreshButton').addEventListener('click', refresh);
    $('redeemForm').addEventListener('submit', submitRedeem);
    const invoiceTabs = document.querySelectorAll('#invoicePage [aria-controls]');
    invoiceTabs.forEach(button => button.addEventListener('click', () => {
        invoiceTabs.forEach(tab => {
            const active = tab === button;
            tab.classList.toggle('active', active);
            tab.setAttribute('aria-pressed', String(active));
            $(tab.getAttribute('aria-controls')).hidden = !active;
        });
        if (button === $('invoiceRecordsTab')) loadInvoices();
    }));
    function setInvoiceType(personal) {
        $('invoiceTaxField').hidden = personal;
        $('invoiceTaxId').disabled = personal;
        $('invoiceTitle').placeholder = personal ? '请输入个人姓名' : '请输入单位全称';
    }
    $('invoiceAll').addEventListener('click', () => { $('invoiceAmount').value = (invoice.available / 100).toFixed(2); });
    $('invoiceRefundConfirmed').addEventListener('change', updateInvoiceButtons);
    $('invoiceForm').addEventListener('change', event => {
        if (event.target.name === 'invoiceType') setInvoiceType($('invoicePersonal').checked);
    });
    $('invoiceForm').addEventListener('reset', () => {
        setInvoiceType(false);
        $('invoiceSubmit').disabled = true;
    });
    $('invoiceForm').addEventListener('submit', reviewInvoice);
    document.querySelectorAll('[data-usage-period]').forEach(button => button.addEventListener('click', () => {
        overviewUsage.period = button.dataset.usagePeriod;
        renderOverviewUsage();
    }));
    function refreshUsageDay() {
        if (!document.hidden && state.page === 'overview' && overviewUsage.status === 'ready' && overviewUsage.day !== usageDay()) loadOverviewUsage();
    }
    document.addEventListener('visibilitychange', refreshUsageDay);
    setInterval(refreshUsageDay, 60000);
    $('userMenuToggle').addEventListener('click', () => setAccountMenu($('accountDropdown').hidden));
    $('userMenuToggle').addEventListener('keydown', event => {
        if (event.key === 'ArrowDown') {
            event.preventDefault();
            setAccountMenu(true);
            $('accountDropdown').querySelector('a').focus();
        }
    });
    $('logoutButton').addEventListener('click', logout);
    document.addEventListener('click', event => {
        if (!$('accountMenu').contains(event.target)) setAccountMenu(false);
    });
    $('accountMenu').addEventListener('focusout', event => {
        if (!$('accountMenu').contains(event.relatedTarget)) setAccountMenu(false);
    });
    $('menuToggle').addEventListener('click', () => setMenu(!$('sidebar').classList.contains('open')));
    $('sidebarBackdrop').addEventListener('click', () => { setMenu(false); $('menuToggle').focus(); });
    $('sidebar').addEventListener('click', event => {
        if (!event.target.closest('[data-page]')) return;
        if (mobile.matches) $('menuToggle').focus();
        setMenu(false);
    });
    mobile.addEventListener('change', () => setMenu(false));
    document.addEventListener('keydown', event => {
        if (event.key === 'Escape') hideTokenDetail();
        if (event.key === 'Escape') closePricePopover();
        if (event.key === 'Escape') hideModelLog();
        if (event.key === 'Escape' && !$('accountDropdown').hidden) {
            setAccountMenu(false);
            $('userMenuToggle').focus();
        }
        if (event.key === 'Escape' && $('sidebar').classList.contains('open')) {
            setMenu(false);
            $('menuToggle').focus();
        }
        if (event.key === 'Tab' && $('sidebar').classList.contains('open')) {
            const links = [...$('sidebar').querySelectorAll('a')];
            if (event.shiftKey && (document.activeElement === links[0] || document.activeElement === $('menuToggle'))) {
                event.preventDefault(); links.at(-1).focus();
            } else if (!event.shiftKey && document.activeElement === links.at(-1)) {
                event.preventDefault(); links[0].focus();
            }
        }
    });
    $('allNoticesButton').addEventListener('click', showNotices);
    $('noticeBell').addEventListener('click', showNotices);
    window.addEventListener('storage', event => {
        if (event.key !== NOTICE_READ_KEY && event.key !== null) return;
        readNotices = event.newValue;
        updateNoticeBell();
    });
    document.querySelectorAll('[data-close-dialog]').forEach(button => button.addEventListener('click', () => button.closest('dialog').close()));
    document.querySelectorAll('dialog').forEach(dialog => dialog.addEventListener('click', event => {
        const rect = dialog.getBoundingClientRect();
        if (event.target === dialog && (event.clientX < rect.left || event.clientX > rect.right || event.clientY < rect.top || event.clientY > rect.bottom)) dialog.close();
    }));
    $('createApiKey').addEventListener('click', createKey);
    $('modelSearch').addEventListener('input', () => { clearTimeout(searchTimer); searchTimer = setTimeout(renderProviders, 180); });
    $('modelOwner').addEventListener('change', renderProviders);
    document.querySelectorAll('[data-model-type]').forEach(button => button.addEventListener('click', () => {
        state.modelType = button.dataset.modelType;
        document.querySelectorAll('[data-model-type]').forEach(item => {
            const active = item === button;
            item.classList.toggle('active', active);
            item.setAttribute('aria-pressed', String(active));
        });
        $('providerBilling').textContent = {text: '单价：¥/M tokens', image: '单价：¥/次', video: '单价：¥/秒'}[state.modelType];
        renderProviders();
    }));
    const logObserver = new IntersectionObserver(entries => {
        if (entries.some(entry => entry.isIntersecting) && state.page === 'history' && !state.logError) loadLogs(true);
    }, {rootMargin: '160px 0px'});
    $('exportLogs').addEventListener('click', exportLogs);
    $('tokenTooltip').addEventListener('mouseenter', () => clearTimeout(tokenTooltipTimer));
    $('tokenTooltip').addEventListener('mouseleave', scheduleHideTokenDetail);
    $('modelLogTooltip').addEventListener('pointerenter', () => clearTimeout(modelLogTooltipTimer));
    $('modelLogTooltip').addEventListener('pointerleave', scheduleHideModelLog);
    $('closePricePopover').addEventListener('click', closePricePopover);
    $('pricePopover').addEventListener('pointerenter', () => clearTimeout(pricePopoverTimer));
    $('pricePopover').addEventListener('pointerleave', scheduleHidePricePopover);
    $('pricePopover').addEventListener('focusout', event => {
        if (!$('pricePopover').contains(event.relatedTarget) && event.relatedTarget !== pricePopoverTarget) hidePricePopover();
    });
    $('closePricePopover').addEventListener('keydown', event => {
        if (event.key !== 'Tab') return;
        event.preventDefault();
        const target = pricePopoverTarget;
        const next = target?.closest('.provider-row')?.querySelector('.provider-select-trigger');
        closePricePopover();
        if (!event.shiftKey) next?.focus({preventScroll: true});
    });
    document.addEventListener('pointerdown', event => {
        if (!event.target.closest('.provider-picker, #providerOptions')) hideProviderOptions();
        if (!event.target.closest('.token-button, #tokenTooltip')) hideTokenDetail();
        if (!event.target.closest('.model-price-button, #pricePopover')) hidePricePopover();
        if (!event.target.closest('.model-log-button, #modelLogTooltip')) hideModelLog();
    });
    $('providerOptions').addEventListener('pointerdown', event => event.preventDefault());
    $('providerOptions').addEventListener('pointermove', event => {
        const option = event.target.closest('.provider-option');
        if (option && event.pointerType === 'mouse') activateProviderOption(Number(option.dataset.index));
    });
    $('providerOptions').addEventListener('click', event => {
        const option = event.target.closest('.provider-option');
        if (option) chooseProviderOption(Number(option.dataset.index));
    });
    window.addEventListener('scroll', event => { if (!$('providerOptions').contains(event.target)) hideProviderOptions(); }, true);
    window.addEventListener('resize', hideProviderOptions);
    window.addEventListener('scroll', event => { if (!$('modelLogTooltip').contains(event.target)) hideModelLog(); }, true);
    window.addEventListener('resize', hideModelLog);
    window.addEventListener('scroll', event => { if (!$('pricePopover').contains(event.target)) hidePricePopover(); }, true);
    window.addEventListener('resize', hidePricePopover);
    window.addEventListener('scroll', hideTokenDetail, true);
    window.addEventListener('resize', hideTokenDetail);
    window.addEventListener('hashchange', route);
    window.addEventListener('pageshow', event => { if (event.persisted) location.reload(); });
    route();
    Promise.allSettled([loadAccount(), loadModels(), loadUser()]);
})();
