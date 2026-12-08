const tableContent = document.getElementById('tableContent');
const loadingState = document.getElementById('loadingState');
const emptyState = document.getElementById('emptyState');
const loginState = document.getElementById('loginState');
const permissionState = document.getElementById('permissionState');
const errorState = document.getElementById('errorState');
const logLoadState = document.getElementById('logLoadState');
const logLoadMessage = document.getElementById('logLoadMessage');
const retryLogsButton = document.getElementById('retryLogs');
const totalCostOutput = document.getElementById('logTotalCost');
const totalProfitOutput = document.getElementById('logTotalProfit');
const tokenTooltip = document.getElementById('tokenBreakdownTooltip');
const filterForm = document.getElementById('filterForm');
const userFilterInput = document.getElementById('userFilter');
const excludeUsersFilterInput = document.getElementById('excludeUsersFilter');
const modelFilterInput = document.getElementById('modelFilter');
const fromFilterInput = document.getElementById('fromFilter');
const toFilterInput = document.getElementById('toFilter');
const grantDialog = document.getElementById('grantDialog');
const grantForm = document.getElementById('grantForm');
const grantUserIdInput = document.getElementById('grantUserId');
const grantAmountInput = document.getElementById('grantAmount');
const grantStatus = document.getElementById('grantStatus');
const grantResult = document.getElementById('grantResult');
const submitGrantButton = document.getElementById('submitGrantButton');
const closeGrantDialogButton = document.getElementById('closeGrantDialogButton');
const cancelGrantButton = document.getElementById('cancelGrantButton');
const CNY_PER_MILLION_CREDITS = 0.3;
let logStart = -1;
let logLimit = 100;
let logLoading = false;
let logCount = 0;
let totalCost = 0;
let totalProfit = 0;
let requestId = 0;
let activeFilters = {};

function formatTokens(value) {
    return new Intl.NumberFormat('zh-CN').format(Math.max(0, Math.floor(Number(value) || 0)));
}

function formatQuota(value) {
    const quota = Number(value);
    return Number.isFinite(quota) ? new Intl.NumberFormat('zh-CN').format(Math.trunc(quota)) : '-';
}

function isNonnegativeAmount(value) {
    return Number.isFinite(value) && value >= 0;
}

function formatCost(value) {
    if (!isNonnegativeAmount(value)) return '-';
    if (value > 0 && value < 0.0000001) return '<¥0.0000001';
    return '¥' + new Intl.NumberFormat('zh-CN', {minimumFractionDigits: 2, maximumFractionDigits: 7}).format(value);
}

function calculateProfit(log) {
    const usage = chargedUsage(log);
    if (!isNonnegativeAmount(usage) || !isNonnegativeAmount(log.cost)) return NaN;
    return usage / 1000000 * CNY_PER_MILLION_CREDITS - log.cost;
}

function formatProfit(profit) {
    if (!Number.isFinite(profit)) return '-';
    if (profit < 0 && profit > -0.0000001) return '>-¥0.0000001';
    return (profit < 0 ? '-' : '') + formatCost(Math.abs(profit));
}

function updateLogTotals() {
    totalCostOutput.textContent = formatCost(tableContent.hidden ? 0 : totalCost);
    totalProfitOutput.textContent = formatProfit(tableContent.hidden ? 0 : totalProfit);
}

function formatTokenDetail(value) {
    const tokens = Math.max(0, Math.floor(Number(value) || 0));
    return tokens ? formatTokens(tokens) : '-';
}

function formatTime(value) {
    const date = new Date(Number(value) * 1000);
    if (!Number.isFinite(date.getTime())) return '-';
    return new Intl.DateTimeFormat('zh-CN', {
        year:'numeric', month:'2-digit', day:'2-digit', hour:'2-digit', minute:'2-digit', second:'2-digit', hour12:false
    }).format(date);
}

function formatDuration(value, allowZero = false) {
    if (value == null) return '-';
    const seconds = Number(value);
    if (!Number.isFinite(seconds) || seconds < 0 || (!allowZero && seconds === 0) || seconds > 1e6) return '-';
    return Number(seconds.toFixed(2));
}

function formatTps(log) {
    const output = Math.max(0, Number(log.output) || 0);
    const total = Number(log.total);
    if (!Number.isFinite(total) || total <= 0 || total > 1e6 || output <= 0) return '-';
    return Number((output / total).toFixed(2));
}

function isImageLog(log) {
    return log?.isimage === true || Number(log?.isimage) === 1;
}

function chargedUsage(log) {
    if (Object.hasOwn(log, 'useage')) return log.useage;
    const used = Math.max(0, Math.floor(Number(log.used_tokens) || 0));
    const multiply = Math.max(0, Number(log.multiply) || 0);
    return Math.ceil(used * multiply);
}

function hideTokenBreakdown() {
    tokenTooltip.hidden = true;
}

function showTokenBreakdown(target, log) {
    document.getElementById('tooltipInput').textContent = formatTokenDetail(log.input);
    document.getElementById('tooltipOutput').textContent = formatTokenDetail(log.output);
    document.getElementById('tooltipCache').textContent = formatTokenDetail(log.cache);
    document.getElementById('tooltipMakecache').textContent = formatTokenDetail(log.makecache);
    const hourlyCache = Math.max(0, Number(log.makecache_1h) || 0);
    document.getElementById('tooltipMakecache1hRow').hidden = hourlyCache <= 0;
    document.getElementById('tooltipMakecache1h').textContent = formatTokenDetail(hourlyCache);
    document.getElementById('tooltipCostCache').textContent = formatTokens(log.costcache);
    document.getElementById('tooltipCostMakecache').textContent = formatTokens(log.costmakecache);
    const upstreamHourlyCache = Number(log.costmakecache_1h) || 0;
    document.getElementById('tooltipCostMakecache1hRow').hidden = upstreamHourlyCache === 0;
    document.getElementById('tooltipCostMakecache1h').textContent = formatTokens(upstreamHourlyCache);
    document.getElementById('tooltipCachereturn').textContent = formatTokenDetail(log.cachereturn);
    document.getElementById('tooltipWebsearch').textContent = formatTokenDetail(log.websearch);
    tokenTooltip.hidden = false;
    const targetRect = target.getBoundingClientRect();
    const tooltipRect = tokenTooltip.getBoundingClientRect();
    const margin = 8;
    const gap = 8;
    let left = targetRect.right - tooltipRect.width;
    let top = targetRect.top - tooltipRect.height - gap;
    if (top < margin) top = targetRect.bottom + gap;
    left = Math.min(Math.max(margin, left), window.innerWidth - tooltipRect.width - margin);
    top = Math.min(Math.max(margin, top), window.innerHeight - tooltipRect.height - margin);
    tokenTooltip.style.left = `${Math.round(left)}px`;
    tokenTooltip.style.top = `${Math.round(top)}px`;
}

function showState(element) {
    hideTokenBreakdown();
    [tableContent, loadingState, emptyState, loginState, permissionState, errorState].forEach(item => {
        item.hidden = item !== element;
    });
    updateLogTotals();
}

function appendTextCell(row, value, className = '') {
    const cell = document.createElement('td');
    cell.textContent = value;
    if (className) cell.className = className;
    row.appendChild(cell);
    return cell;
}

function statusMeta(value) {
    const stable = Number(value);
    if (stable === 1) return {label:'成功', className:'success'};
    if (stable >= 1000) return {label:'上游错误', className:'upstream'};
    if (stable >= 2) return {label:'请求错误', className:'request'};
    return {label:'待检查', className:'unknown'};
}

function appendStatusCell(row, stable, finishReason) {
    const meta = statusMeta(stable);
    const cell = document.createElement('td');
    const label = document.createElement('span');
    label.className = `status-label ${meta.className}`;
    label.textContent = meta.label;
    cell.appendChild(label);
    const detail = [Number(stable) === 1 ? '' : `#${Number(stable) || 0}`, finishReason].filter(Boolean).join(' · ');
    if (detail) {
        const code = document.createElement('span');
        code.className = 'status-code';
        code.textContent = detail;
        cell.appendChild(code);
    }
    row.appendChild(cell);
}

function appendUserCell(row, log) {
    const cell = document.createElement('td');
    const content = document.createElement('div');
    const identity = document.createElement('div');
    const name = document.createElement('span');
    const id = document.createElement('span');
    const grantButton = document.createElement('button');
    content.className = 'user-content';
    name.className = 'user-name';
    id.className = 'user-id';
    name.textContent = log.user || '未知用户';
    id.textContent = log.userid || '-';
    identity.append(name, id);
    grantButton.className = 'user-grant-button';
    grantButton.type = 'button';
    grantButton.textContent = '+';
    grantButton.title = `调整 ${log.user || log.userid} 的额度`;
    grantButton.setAttribute('aria-label', grantButton.title);
    grantButton.addEventListener('click', () => openGrantDialog(log.userid, log.user));
    content.append(identity, grantButton);
    cell.appendChild(content);
    row.appendChild(cell);
}

function appendUsageCell(row, log) {
    const image = isImageLog(log);
    const used = Math.max(0, Math.floor(Number(log.used_tokens) || 0));
    const cell = document.createElement('td');
    const target = document.createElement('span');
    target.className = image ? 'token-total image-total' : 'token-total';
    target.textContent = image ? (used ? `${formatTokens(used)} 次` : '失败') : formatTokens(used);
    if (!image) {
        target.tabIndex = 0;
        target.addEventListener('mouseenter', () => showTokenBreakdown(target, log));
        target.addEventListener('mouseleave', hideTokenBreakdown);
        target.addEventListener('focus', () => showTokenBreakdown(target, log));
        target.addEventListener('blur', hideTokenBreakdown);
    }
    cell.appendChild(target);
    row.appendChild(cell);
}

function appendInfoCell(row, info) {
    const cell = document.createElement('td');
    if (!info) {
        cell.textContent = '-';
    } else {
        const detail = document.createElement('details');
        detail.className = 'error-detail';
        const summary = document.createElement('summary');
        const content = document.createElement('pre');
        summary.textContent = '查看';
        content.textContent = info;
        detail.append(summary, content);
        cell.appendChild(detail);
    }
    row.appendChild(cell);
}

function appendRechargeRow(row, log) {
    appendTextCell(row, formatTime(log.time));
    appendUserCell(row, log);
    const statusCell = document.createElement('td');
    const label = document.createElement('span');
    label.className = 'status-label request';
    label.textContent = '充值';
    statusCell.appendChild(label);
    row.appendChild(statusCell);
    appendTextCell(row, '卡密充值', 'model-cell');
    appendTextCell(row, '卡密兑换');
    appendTextCell(row, '-');
    appendTextCell(row, '-');
    appendTextCell(row, '-');
    appendTextCell(row, '-');
    appendTextCell(row, '+' + formatTokens(chargedUsage(log)));
    appendTextCell(row, '-');
    appendTextCell(row, '-');
    appendInfoCell(row, log.info);
}

function renderRows(items) {
    const body = document.getElementById('logBody');
    for (const log of items) {
        const image = isImageLog(log);
        const row = document.createElement('tr');
        if (Number(log.isimage) === 3) {
            appendRechargeRow(row, log);
            body.appendChild(row);
            continue;
        }
        appendTextCell(row, formatTime(log.time));
        appendUserCell(row, log);
        appendStatusCell(row, log.stable, log.finish_reason);
        appendTextCell(row, log.model || '-', 'model-cell');
        const provider = Number(log.isauto) === 1 ? `auto(${log.provider || '-'})` : log.provider || '-';
        appendTextCell(row, Number(log.isswitch) === 1 ? `${provider}（已切换）` : provider);
        appendUsageCell(row, log);
        appendTextCell(row, image ? '-' : formatDuration(log.first, true));
        appendTextCell(row, formatDuration(log.total));
        appendTextCell(row, formatTps(log));
        appendTextCell(row, formatTokens(chargedUsage(log)));
        const profit = calculateProfit(log);
        appendTextCell(row, formatCost(log.cost));
        appendTextCell(row, formatProfit(profit));
        appendInfoCell(row, log.info);
        body.appendChild(row);
        if (isNonnegativeAmount(log.cost)) totalCost += log.cost;
        if (Number.isFinite(profit)) totalProfit += profit;
    }
}

function localTimeSeconds(input) {
    if (!input.value) return 0;
    const milliseconds = new Date(input.value).getTime();
    return Number.isFinite(milliseconds) ? Math.floor(milliseconds / 1000) : NaN;
}

function applyFilters() {
    const from = localTimeSeconds(fromFilterInput);
    const to = localTimeSeconds(toFilterInput);
    toFilterInput.setCustomValidity('');
    if (!Number.isFinite(from) || !Number.isFinite(to)) {
        toFilterInput.setCustomValidity('请输入有效的时间');
        return toFilterInput.reportValidity();
    }
    if (from && to && from > to) {
        toFilterInput.setCustomValidity('结束时间不能早于开始时间');
        return toFilterInput.reportValidity();
    }
    activeFilters = {};
    const user = userFilterInput.value.trim();
    if (user) activeFilters.user = user;
    const excluded = excludeUsersFilterInput.value.split(/[,，\s]+/).filter(Boolean);
    if (excluded.length) activeFilters.exclude_users = excluded;
    const model = modelFilterInput.value.trim();
    if (model) activeFilters.model = model;
    if (from) activeFilters.from = from;
    if (to) activeFilters.to = to;
    loadLogs();
}

function clearFilters() {
    filterForm.reset();
    toFilterInput.setCustomValidity('');
    activeFilters = {};
    loadLogs();
}

function selectedGrantMode() {
    return grantForm.elements.grantMode.value;
}

function calculatedGrantAmount() {
    const amount = Number(grantAmountInput.value);
    if (selectedGrantMode() === 'direct') return Math.trunc(amount);
    return Math.trunc(amount / CNY_PER_MILLION_CREDITS * 1000000);
}

function updateGrantPreview() {
    const direct = selectedGrantMode() === 'direct';
    document.getElementById('grantAmountLabel').textContent = direct ? '额度' : '金额';
    document.getElementById('grantFormula').textContent = direct ? '输入值将直接计入总额度' : '每 0.3 换算为 1,000,000 额度';
    grantAmountInput.placeholder = direct ? '1000000' : '0.30';
    const added = calculatedGrantAmount();
    document.getElementById('grantPreviewValue').textContent = grantAmountInput.value ? formatQuota(added) : '-';
}

function resetGrantFeedback() {
    grantStatus.hidden = true;
    grantStatus.className = 'grant-status';
    grantStatus.textContent = '';
    grantResult.hidden = true;
}

function openGrantDialog(userid = '', username = '') {
    grantForm.reset();
    resetGrantFeedback();
    grantUserIdInput.value = typeof userid === 'string' && userid.length === 8 ? userid : '';
    document.getElementById('grantDialogSubtitle').textContent = username ? `${username} · ${userid}` : '调整账户的 API 可用额度';
    updateGrantPreview();
    grantDialog.showModal();
    (grantUserIdInput.value ? grantAmountInput : grantUserIdInput).focus();
}

function closeGrantDialog() {
    if (!submitGrantButton.disabled) grantDialog.close();
}

function setGrantSubmitting(submitting) {
    grantForm.querySelectorAll('input').forEach(input => { input.disabled = submitting; });
    closeGrantDialogButton.disabled = submitting;
    cancelGrantButton.disabled = submitting;
    submitGrantButton.disabled = submitting;
    submitGrantButton.textContent = submitting ? '正在调整...' : '确认调整';
}

async function submitGrant() {
    if (!grantForm.reportValidity()) return;
    const userid = grantUserIdInput.value;
    const mode = selectedGrantMode();
    const amount = Number(grantAmountInput.value);
    resetGrantFeedback();
    setGrantSubmitting(true);
    grantStatus.hidden = false;
    grantStatus.textContent = '正在调整用户额度...';
    try {
        const response = await fetch('/api/gpt5_admin_add_token', {
            method:'POST',
            headers:{'Content-Type':'application/json'},
            body:JSON.stringify({
                userid,
                mode,
                amount
            })
        });
        const text = await response.text();
        let data;
        try { data = text ? JSON.parse(text) : {}; }
        catch (_) { throw new Error(text || '无法读取服务器响应'); }
        const message = data?.error?.message;
        if (!response.ok || message) {
            if (response.status === 401) throw new Error('登录状态已失效');
            if (response.status === 403) throw new Error('当前账号没有调整额度的权限');
            if (response.status === 404) throw new Error('未找到该用户');
            throw new Error(message || `请求失败（HTTP ${response.status}）`);
        }
        grantStatus.hidden = true;
        grantResult.hidden = false;
        document.getElementById('grantResultUser').textContent = data.user ? `${data.user} · ${data.userid}` : data.userid;
        document.getElementById('grantResultAdded').textContent = formatQuota(data.added);
        document.getElementById('grantResultLimit').textContent = formatQuota(data.token_limit);
        document.getElementById('grantResultUsed').textContent = formatQuota(data.token_used);
    } catch (error) {
        grantStatus.className = 'grant-status error';
        grantStatus.textContent = error.message || '调整额度失败';
    } finally {
        setGrantSubmitting(false);
    }
}

async function loadLogs(append = false) {
    if (append && (logLoading || logStart === -1)) return;
    const id = ++requestId;
    const limit = append ? Math.min(logLimit + 100, 500) : 100;
    logLoading = true;
    logObserver.disconnect();
    logLoadState.classList.remove('error');
    logLoadMessage.textContent = '正在加载更多记录…';
    retryLogsButton.hidden = true;
    if (!append) {
        logStart = -1;
        logCount = 0;
        totalCost = 0;
        totalProfit = 0;
        document.getElementById('logBody').replaceChildren();
        showState(loadingState);
    }
    try {
        const response = await fetch('/api/gpt5_admin_log_list', {
            method:'POST',
            headers:{'Content-Type':'application/json'},
            body:JSON.stringify({start: logStart, limit, ...activeFilters})
        });
        const text = await response.text();
        if (id !== requestId) return;
        let data;
        try { data = text ? JSON.parse(text) : {}; }
        catch (_) { throw new Error(text || '无法读取服务器响应'); }
        const message = data?.error?.message || '';
        if (!response.ok || message) {
            if (response.status === 401 || /log in/i.test(message)) return showState(loginState);
            if (response.status === 403 || /permission/i.test(message)) return showState(permissionState);
            throw new Error(message || `请求失败（HTTP ${response.status}）`);
        }
        logStart = data.end;
        logLimit = limit;
        logCount += data.item.length;
        const filtered = Object.keys(activeFilters).length ? ' · 筛选结果' : '';
        document.getElementById('recordSummary').textContent = `已加载 ${formatTokens(logCount)} 条 · 按时间倒序${filtered} · 活跃连接 ${formatTokens(data.active)}`;
        if (!logCount) {
            emptyState.textContent = Object.keys(activeFilters).length ? '没有符合筛选条件的日志记录' : '暂无日志记录';
            return showState(emptyState);
        }
        renderRows(data.item);
        logLoadMessage.textContent = logStart === -1 ? '已加载全部记录' : '继续向下滚动加载更多';
        if (append) updateLogTotals();
        else showState(tableContent);
    } catch (error) {
        if (id !== requestId) return;
        if (append) {
            logLoadState.classList.add('error');
            logLoadMessage.textContent = error.message || '加载日志失败';
            retryLogsButton.hidden = false;
        } else {
            errorState.textContent = error.message || '加载日志失败';
            showState(errorState);
        }
    } finally {
        if (id === requestId) {
            logLoading = false;
            if (!tableContent.hidden && logStart !== -1 && retryLogsButton.hidden) logObserver.observe(logLoadState);
        }
    }
}

const logObserver = new IntersectionObserver(entries => {
    if (entries.some(entry => entry.isIntersecting) && !tableContent.hidden && retryLogsButton.hidden) loadLogs(true);
}, {rootMargin: '160px 0px'});
retryLogsButton.addEventListener('click', () => loadLogs(true));
document.getElementById('refreshButton').addEventListener('click', () => loadLogs());
document.getElementById('openGrantDialogButton').addEventListener('click', () => openGrantDialog());
closeGrantDialogButton.addEventListener('click', closeGrantDialog);
cancelGrantButton.addEventListener('click', closeGrantDialog);
grantDialog.addEventListener('cancel', event => {
    if (submitGrantButton.disabled) event.preventDefault();
});
grantDialog.addEventListener('click', event => {
    if (event.target === grantDialog) closeGrantDialog();
});
grantForm.addEventListener('submit', event => {
    event.preventDefault();
    submitGrant();
});
grantForm.addEventListener('change', event => {
    if (event.target.name === 'grantMode') {
        grantAmountInput.value = '';
        grantAmountInput.setCustomValidity('');
        resetGrantFeedback();
        updateGrantPreview();
    }
});
grantAmountInput.addEventListener('input', () => {
    grantAmountInput.setCustomValidity('');
    resetGrantFeedback();
    updateGrantPreview();
});
grantUserIdInput.addEventListener('input', () => {
    document.getElementById('grantDialogSubtitle').textContent = '调整账户的 API 可用额度';
    resetGrantFeedback();
});
filterForm.addEventListener('submit', event => {
    event.preventDefault();
    applyFilters();
});
document.getElementById('clearFilterButton').addEventListener('click', clearFilters);
[fromFilterInput, toFilterInput].forEach(input => {
    input.addEventListener('input', () => toFilterInput.setCustomValidity(''));
});
window.addEventListener('scroll', hideTokenBreakdown, true);
window.addEventListener('resize', hideTokenBreakdown);

loadLogs();
