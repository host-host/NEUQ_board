const modelCatalog = new Map();
let isAdmin = false; // 当前用户是否有授权模型权限
let isLoggedIn = false;
let gpt5ApiKey = '';
let defaultProviders = {};
let requestSettings = { max_tokens: '' };
let batchDeleteMode = false;
const selectedHistoryIds = new Set();

function syncChatTitle(id, title) {
    const normalizedTitle = typeof title === 'string' && title ? title : '新对话';
    const historyItem = [...document.querySelectorAll('.history-item')]
        .find(item => item.dataset.id === id);
    const historyTitle = historyItem?.querySelector('.history-title');
    if (historyTitle) historyTitle.textContent = normalizedTitle;
    if (id === currentChatId && currentChatOwned) {
        document.getElementById('currentChatTitleDisplay').textContent = normalizedTitle;
    }
    return normalizedTitle;
}

async function parseGpt5Json(response) {
    const text = await response.text();
    let data;
    try {
        data = text ? JSON.parse(text) : {};
    } catch (error) {
        throw new Error(text || `请求失败（HTTP ${response.status}）`);
    }
    const apiMessage = data?.error?.message;
    if (!response.ok || apiMessage) {
        throw new Error(apiMessage || `请求失败（HTTP ${response.status}）`);
    }
    return data;
}

function normalizeAccountData(data) {
    if (!data || typeof data !== 'object' || Array.isArray(data) || Array.isArray(data.keys)) return data;
        const map = data.key && typeof data.key === 'object' && !Array.isArray(data.key) ? data.key : {};
        return {...data, keys: Object.entries(map).map(([key, raw]) => {
            const info = raw && typeof raw === 'object' && !Array.isArray(raw) ? raw : {};
            const providers = info.provider && typeof info.provider === 'object' && !Array.isArray(info.provider) ? info.provider : {};
            return {key, name: typeof info.name === 'string' ? info.name : '', providers};
        })};
}

async function fetchGpt5Account(body) {
    const response = await fetch('/api/gpt5_apikey', {
        method: 'POST',
        headers: {'Content-Type': 'application/json'},
        body: JSON.stringify(body)
    });
    return normalizeAccountData(await parseGpt5Json(response));
}

function pickWebApiKey(keys) {
    const chosen = keys[0];
    if (chosen && typeof chosen.key === 'string' && chosen.key.startsWith('sk-')) return chosen;
    return null;
}

async function ensureGpt5ApiKey() {
    if (gpt5ApiKey) return gpt5ApiKey;
    if (!isLoggedIn) throw new Error('请先登录后再发送消息');
    let data = await fetchGpt5Account({});
    let keys = Array.isArray(data.keys) ? data.keys : [];
    if (!keys.length) {
        data = await fetchGpt5Account({create: true});
        keys = Array.isArray(data.keys) ? data.keys : [];
    }
    const chosen = pickWebApiKey(keys);
    if (!chosen) {
        throw new Error('服务器没有返回有效的 API 密钥');
    }
    gpt5ApiKey = chosen.key;
    defaultProviders = chosen.providers || {};
    updateSidebarProvider();
    if (document.getElementById('selectionModal').open) renderProviderOptions();
    return gpt5ApiKey;
}

async function initializeGpt5ApiKey() {
    if (!isLoggedIn) return;
    try {
        await ensureGpt5ApiKey();
    } catch (error) {
        console.error('初始化 GPT API 密钥失败:', error);
    }
}

async function resolveGpt5ConversationId(responseId) {
    let lastError = null;
    for (let attempt = 0; attempt < 20; attempt++) {
        try {
            const response = await fetch('/api/gpt5_resolve', {
                method: 'POST',
                headers: {'Content-Type': 'application/json'},
                body: JSON.stringify({response_id: responseId})
            });
            const data = await parseGpt5Json(response);
            if (data.con_id) return data.con_id;
        } catch (error) {
            lastError = error;
        }
        await new Promise(resolve => setTimeout(resolve, 100));
    }
    throw lastError || new Error('无法定位本地会话记录');
}

function normalizeModelFormat(format) {
    return ['responses', 'claude', 'gemini'].includes(format) ? format : 'completions';
}

async function readChatStream(response, format, reply, chat) {
    if (response.headers.get('content-type')?.includes('application/json')) {
        const data = await parseGpt5Json(response);
        throw new Error(data.message || '服务器没有返回流式响应');
    }
    const readEvent = {
        completions: readCompletionsEvent,
        responses: readResponsesEvent,
        claude: readClaudeEvent,
        gemini: readGeminiEvent
    }[format];
    const reader = response.body.getReader();
    const decoder = new TextDecoder();
    let buffer = '';
    let done = false;
    while (!done) {
        const chunk = await reader.read();
        done = chunk.done;
        if (chat !== activeChat) continue;
        buffer += done ? decoder.decode() + '\n' : decoder.decode(chunk.value, {stream: true});
        const lines = buffer.split('\n');
        buffer = lines.pop();
        for (const line of lines) {
            if (!line.startsWith('data:')) continue;
            const payload = line.slice(5).trim();
            if (!payload || payload === '[DONE]') continue;
            let event;
            try { event = JSON.parse(payload); } catch { continue; }
            if (event.error || event.type === 'error' || event.type === 'response.failed') {
                throw new Error(event.error?.message || event.response?.error?.message || event.message || '请求失败');
            }
            readEvent(event, reply);
        }
        reply.update();
    }
}

function updateModelCompatibilityWarning() {
    const warning = document.getElementById('modelCompatibilityWarning');
    const modelName = document.getElementById('selectButton')?.textContent;
    if (!warning) return;
    warning.hidden = !currentChatFormat || !modelCatalog.has(modelName) ||
        availableModelVariants(modelName).some(variant => variant.format === currentChatFormat);
    if (!warning.hidden) {
        const recommendedModel = {responses: 'OpenAI', claude: 'Claude', gemini: 'Gemini', completions: '兼容 Chat Completions'}[currentChatFormat];
        warning.textContent = `当前模型对当前对话可能不可用，建议切换 ${recommendedModel} 的模型。`;
    }
}

function availableModelVariants(name, requireAccess = true) {
    const model = modelCatalog.get(name);
    if (!model) return [];
    return model.variants.filter(variant => !requireAccess || variant.isPublic || isAdmin);
}

function updateSidebarProvider() {
    const selected = document.getElementById('selectButton');
    const name = selected.textContent;
    const defaultProvider = defaultProviders[name] === 'ban' ? '禁止调用' : defaultProviders[name];
    const defaultLabel = typeof defaultProvider === 'string' && defaultProvider ? `默认(${defaultProvider})` : '默认';
    document.getElementById('sidebarProvider').textContent = modelCatalog.has(name)
        ? selected.dataset.provider || defaultLabel
        : '—';
}

function setSelectedModel(name, provider = '') {
    const selectButton = document.getElementById('selectButton');
    const allVariants = availableModelVariants(name, false);
    const variants = availableModelVariants(name).filter(item => !provider || item.provider === provider);
    if (!selectButton || allVariants.length === 0) return;
    if (variants.length === 0) {
        alert('该模型需要授权后使用');
        return;
    }
    const variant = variants.find(item => item.format === currentChatFormat) || variants[0];
    selectButton.textContent = name;
    selectButton.dataset.provider = provider;
    selectButton.dataset.format = variant.format;
    updateSidebarProvider();
    document.querySelectorAll('#modelsContainer button').forEach(button => {
        button.setAttribute('aria-pressed', button.textContent === name);
    });
    if (document.getElementById('selectionModal').open) renderProviderOptions();
    updateModelCompatibilityWarning();
    requestSettings.max_tokens = '';
    showMaxTokensPresets();
    const label = document.querySelector('.max-tokens-label');
    const activeFormat = currentChatFormat || variant.format;
    const tokenFieldName = activeFormat === 'responses' ? 'max_output_tokens'
        : activeFormat === 'gemini' ? 'maxOutputTokens' : 'max_tokens';
    if (label) label.textContent = tokenFieldName;
    const customInput = document.getElementById('settingsMaxTokens');
    if (customInput) customInput.placeholder = tokenFieldName;
}

function toggleRequestSettings(event) {
    event.stopPropagation();
    document.getElementById('requestSettingsPopover').classList.toggle('active');
}

function setMaxTokensPreset(value, event) {
    requestSettings.max_tokens = String(value);
    document.querySelectorAll('.max-tokens-option').forEach(button => button.classList.remove('active'));
    event.currentTarget.classList.add('active');
}

function showCustomMaxTokens() {
    document.getElementById('maxTokensPresets').style.display = 'none';
    document.getElementById('maxTokensCustom').style.display = 'flex';
    const input = document.getElementById('settingsMaxTokens');
    input.value = requestSettings.max_tokens || '';
    input.focus();
}

function showMaxTokensPresets() {
    document.getElementById('maxTokensPresets').style.display = 'flex';
    document.getElementById('maxTokensCustom').style.display = 'none';
    const currentValue = requestSettings.max_tokens;
    const options = document.querySelectorAll('.max-tokens-option');
    options.forEach(button => button.classList.remove('active'));
    const selectedOption = [...options].find(button => button.dataset.value === currentValue);
    (selectedOption || options[options.length - 1])?.classList.add('active');
}

function setCustomMaxTokens(value) {
    const number = Number(value);
    requestSettings.max_tokens = Number.isInteger(number) && number > 0 ? String(number) : '';
}

document.addEventListener('click', () => {
    document.getElementById('requestSettingsPopover')?.classList.remove('active');
});
function loaduser() {//加载用户信息
    document.getElementById('drop').href = "/login";
    return fetch('/api/user')
    .then(response => {
        if(!response.ok) throw new Error('Network response was not ok');
        return response.json();
    })
    .then(data => {
        isAdmin = data.admin === true;
        isLoggedIn = Boolean(data.name);
        if (!data.name) {
            gpt5ApiKey = '';
            defaultProviders = {};
            document.getElementById('drop').style.display = 'block';
            document.getElementById('userContainer').style.display = 'none';
        } else {
            document.getElementById('drop').style.display = 'none';
            document.getElementById('userContainer').style.display = 'flex';
            document.getElementById('username').textContent = data.name;
        }
    })
    .catch(error => {
        console.log("用户信息加载失败：", error);
    });
}
async function handleLogout(event) {//注销登录
    event.preventDefault();
    const response = await fetch('/api/logout', { method: 'POST' });
    location.reload();
}
function openModelPicker() {
    renderProviderOptions();
    document.getElementById('selectionModal').showModal();
    focusPickerPage('modelsContainer', false);
}

function selectModelInPicker(name) {
    if (document.getElementById('selectButton').textContent !== name) setSelectedModel(name);
    focusPickerPage('providerOptions');
}

function focusPickerPage(id, animate = true) {
    const list = document.getElementById(id);
    const isMobile = window.matchMedia('(max-width: 768px)').matches;
    if (isMobile) {
        const smooth = animate && !window.matchMedia('(prefers-reduced-motion: reduce)').matches;
        list.closest('section').scrollIntoView({behavior: smooth ? 'smooth' : 'instant', block: 'nearest', inline: 'start'});
    }
    list.querySelector('[aria-pressed="true"]')?.focus({preventScroll: isMobile});
}

function renderProviderOptions() {
    const selected = document.getElementById('selectButton');
    const name = selected.textContent;
    const variants = availableModelVariants(name);
    const options = document.getElementById('providerOptions');
    options.replaceChildren();
    if (!variants.length) return;
    const providers = new Set(['', ...variants.map(variant => variant.provider)]);
    const defaultProvider = defaultProviders[name] === 'ban' ? '禁止调用' : defaultProviders[name];
    for (const provider of providers) {
        const row = document.createElement('div');
        row.className = 'provider-option';
        const button = document.createElement('button');
        button.type = 'button';
        button.textContent = provider || '默认';
        button.setAttribute('aria-pressed', provider === selected.dataset.provider);
        button.onclick = () => {
            setSelectedModel(name, provider);
            focusPickerPage('providerOptions');
        };
        row.appendChild(button);
        if (!provider && typeof defaultProvider === 'string' && defaultProvider) {
            const text = document.createElement('small');
            text.textContent = `(${defaultProvider})`;
            row.appendChild(text);
        }
        options.appendChild(row);
    }
}

async function fetchModels() {//获取 AI 模型列表
    try {
        const response = await fetch('/api/gpt5_model_list', { method: 'POST' });
        const configs = await response.json();
        modelCatalog.clear();
        const addModelVariant = (name, provider, providerConfig, format) => {
            if (typeof name !== 'string' || !name) return;
            if (!modelCatalog.has(name)) {
                modelCatalog.set(name, {name, variants: []});
            }
            const model = modelCatalog.get(name);
            const isPublic = providerConfig.public === true;
            const existing = model.variants.find(variant =>
                variant.provider === provider && variant.format === format);
            if (existing) existing.isPublic = existing.isPublic || isPublic;
            else model.variants.push({provider, format, isPublic});
        };
        const resolveProviderConfig = (modelConfig, provider) => {
            if (provider !== 'auto') return configs.provider?.[provider];
            const providerIds = modelConfig?.auto?.provider;
            if (!Array.isArray(providerIds)) return null;
            const providers = providerIds.map(id => configs.provider?.[id]).filter(Boolean);
            if (!providers.length) return null;
            return {...modelConfig.auto, public: providers.some(item => item.public === true)};
        };
        for (const [name, modelConfig] of Object.entries(configs.model || {})) {
            const formats = Array.isArray(modelConfig?.format) ? modelConfig.format.filter(format =>
                ['completions', 'responses', 'claude', 'gemini'].includes(format)) : [];
            if (!formats.length) continue;
            const providers = modelConfig?.provider;
            if (!Array.isArray(providers)) continue;
            providers.forEach(provider => {
                const providerConfig = resolveProviderConfig(modelConfig, provider);
                if (providerConfig) formats.forEach(format => addModelVariant(name, provider, providerConfig, format));
            });
        }
        const container = document.getElementById('modelsContainer');
        container.innerHTML = '';
        const accessibleModels = [...modelCatalog.values()].filter(model => availableModelVariants(model.name).length > 0);
        const groups = new Map();
        for (const model of accessibleModels) {
            const owner = configs.model[model.name].owner;
            const label = (typeof owner === 'string' && owner.trim()) || '其他';
            if (!groups.has(label)) {
                const group = document.createElement('div');
                group.className = 'model-options model-owner-group';
                const heading = document.createElement('h4');
                heading.textContent = label;
                group.appendChild(heading);
                groups.set(label, group);
                container.appendChild(group);
            }
            const button = document.createElement('button');
            button.type = 'button';
            button.textContent = model.name;
            button.onclick = () => selectModelInPicker(model.name);
            groups.get(label).appendChild(button);
        }
        const defaultModel = accessibleModels[0];
        if (defaultModel) setSelectedModel(defaultModel.name);
        else document.getElementById('selectButton').textContent = '暂无可用模型';
    } catch (error) {
        document.getElementById('modelsContainer').innerHTML = '<li style="color: red">模型加载失败</li>';
    }
}
async function loadUserHistory() {//加载用户历史记录
    const historyList = document.getElementById('historyList');
    batchDeleteMode = false;
    selectedHistoryIds.clear();
    updateBatchDeleteControls();
    try {
        if (!isLoggedIn) {
            historyList.innerHTML = '<div class="no-history-tip">登录后可保存和查看历史对话</div>';
            updateBatchDeleteControls();
            return [];
        }
        const response = await fetch('/api/gpt5_history_list', {
            method: 'POST',
            headers: {'Content-Type': 'application/json'},
            body: '{}'
        });
        const histories = await parseGpt5Json(response);
        if (!Array.isArray(histories)) throw new Error('历史记录格式错误');
        historyList.innerHTML = '';
        if (histories.length === 0) {
            historyList.innerHTML = '<div class="no-history-tip">暂无历史对话</div>';
            updateBatchDeleteControls();
            return [];
        }
        const ids = [];
        const sortedHistories = histories
            .map((history, index) => ({history, index}))
            .sort((a, b) => {
                const aUpdateTime = Number(a.history?.updatetime);
                const bUpdateTime = Number(b.history?.updatetime);
                const aTime = Number.isFinite(aUpdateTime) ? aUpdateTime : -Infinity;
                const bTime = Number.isFinite(bUpdateTime) ? bUpdateTime : -Infinity;
                return bTime - aTime || a.index - b.index;
            })
            .map(item => item.history);
        for (const history of sortedHistories) {
            const id = history?.con_id;
            if (typeof id !== 'string' || !id) continue;
            ids.push(id);
            const title = syncChatTitle(id, history.name);
            const itemDiv = document.createElement('a');
            itemDiv.className = `history-item ${id === currentChatId ? 'active' : ''}`;
            itemDiv.dataset.id = id;
            itemDiv.href = `?id=${id}`; 

            const selectCheckbox = document.createElement('input');
            selectCheckbox.type = 'checkbox';
            selectCheckbox.className = 'history-select-checkbox';
            selectCheckbox.title = '选择此对话';
            selectCheckbox.setAttribute('aria-label', '选择此对话');
            selectCheckbox.onclick = (e) => {
                e.stopPropagation();
                toggleHistorySelection(id, selectCheckbox.checked);
            };
            
            const iconSpan = document.createElement('span');
            iconSpan.className = 'history-icon';
            iconSpan.innerHTML = `<svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M21 15a2 2 0 0 1-2 2H7l-4 4V5a2 2 0 0 1 2-2h14a2 2 0 0 1 2 2z"></path></svg>`;
            
            const titleSpan = document.createElement('span');
            titleSpan.className = 'history-title';
            titleSpan.textContent = title;
            
            const renameBtn = document.createElement('button');
            renameBtn.className = 'history-rename-btn';
            renameBtn.innerHTML = `<svg width="12" height="12" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M11 4H4a2 2 0 0 0-2 2v14a2 2 0 0 0 2 2h14a2 2 0 0 0 2-2v-7"></path><path d="M18.5 2.5a2.121 2.121 0 1 1 3 3L12 15l-4 1 1-4 9.5-9.5z"></path></svg>`;
            renameBtn.title = '重命名';
            renameBtn.onclick = (e) => { e.stopPropagation(); e.preventDefault(); renameHistoryChat(id, titleSpan); }; 

            const deleteBtn = document.createElement('button');
            deleteBtn.className = 'history-delete-btn';
            deleteBtn.innerHTML = '×';
            deleteBtn.title = '删除对话';
            deleteBtn.onclick = (e) => { e.stopPropagation(); e.preventDefault(); deleteHistoryChat(id); }; 

            itemDiv.appendChild(selectCheckbox);
            itemDiv.appendChild(iconSpan);
            itemDiv.appendChild(titleSpan);
            itemDiv.appendChild(renameBtn);
            itemDiv.appendChild(deleteBtn);

            itemDiv.onclick = (e) => {
                if (e.button === 0 && !e.ctrlKey && !e.metaKey && !e.shiftKey) {
                    e.preventDefault();
                    if (batchDeleteMode) {
                        toggleHistorySelection(id, !selectedHistoryIds.has(id));
                        return;
                    }
                    selectHistoryChat(id);
                }
            };
            
            historyList.appendChild(itemDiv);
        }
        updateBatchDeleteControls();
        return ids;
    } catch (error) {
        historyList.innerHTML = '<div class="no-history-tip" style="color:red">历史记录加载失败</div>';
        updateBatchDeleteControls();
        return [];
    }
}
async function refreshUserHistory() {
    const refreshBtn = document.getElementById('historyRefreshBtn');
    if (!refreshBtn || refreshBtn.disabled) return;
    refreshBtn.disabled = true;
    refreshBtn.classList.add('is-loading');
    try {
        await loadUserHistory();
    } finally {
        refreshBtn.disabled = false;
        refreshBtn.classList.remove('is-loading');
    }
}
function enterBatchDeleteMode() {//进入历史记录批量管理模式
    if (!document.querySelector('.history-item')) return;
    batchDeleteMode = true;
    selectedHistoryIds.clear();
    document.getElementById('historyList').style.display = 'flex';
    document.getElementById('historyToggleIcon').style.transform = 'rotate(180deg)';
    updateBatchDeleteControls();
}
function exitBatchDeleteMode() {//退出历史记录批量管理模式
    batchDeleteMode = false;
    selectedHistoryIds.clear();
    updateBatchDeleteControls();
}
function toggleHistorySelection(id, selected) {//选中或取消选中单条历史记录
    if (!batchDeleteMode) return;
    if (selected) selectedHistoryIds.add(id);
    else selectedHistoryIds.delete(id);
    updateBatchDeleteControls();
}
function toggleSelectAllHistory(selected) {//全选或取消全选历史记录
    document.querySelectorAll('.history-item').forEach(item => {
        if (selected) selectedHistoryIds.add(item.dataset.id);
        else selectedHistoryIds.delete(item.dataset.id);
    });
    updateBatchDeleteControls();
}
function updateBatchDeleteControls() {//同步批量管理工具栏和历史项状态
    const items = [...document.querySelectorAll('.history-item')];
    const manageBtn = document.getElementById('historyManageBtn');
    const toolbar = document.getElementById('historyBatchToolbar');
    const selectAll = document.getElementById('historySelectAll');
    const selectedCount = document.getElementById('historySelectedCount');
    const deleteBtn = document.getElementById('historyBatchDeleteBtn');
    if (!manageBtn || !toolbar || !selectAll || !selectedCount || !deleteBtn) return;

    manageBtn.style.display = items.length > 0 && !batchDeleteMode ? '' : 'none';
    toolbar.style.display = batchDeleteMode ? 'flex' : 'none';
    const selectedSize = selectedHistoryIds.size;
    selectedCount.textContent = `已选 ${selectedSize} 项`;
    selectAll.checked = items.length > 0 && selectedSize === items.length;
    selectAll.indeterminate = selectedSize > 0 && selectedSize < items.length;
    deleteBtn.disabled = selectedSize === 0;

    items.forEach(item => {
        const selected = selectedHistoryIds.has(item.dataset.id);
        item.classList.toggle('batch-mode', batchDeleteMode);
        item.classList.toggle('selected', selected);
        const checkbox = item.querySelector('.history-select-checkbox');
        if (checkbox) checkbox.checked = selected;
    });
}
async function renameHistoryChat(id, titleElement) {//重命名历史对话
    const currentName = titleElement ? titleElement.textContent : "新对话";
    const newName = prompt("请输入新的对话标题：", currentName);
    if (newName === null) return;
    const trimmedName = newName.trim();
    if (trimmedName === "") {
        alert("标题不能为空！");
        return;
    }
    try {
        const response = await fetch('/api/gpt5_history_rename', {
            method: 'POST',
            headers: {'Content-Type': 'application/json'},
            body: JSON.stringify({con_id: id, title: trimmedName})
        });
        const result = await parseGpt5Json(response);
        if (result.ok === true) {
            syncChatTitle(id, trimmedName);
        } else alert("重命名失败");
    } catch (error) {
        alert("请求失败，请检查网络！");
    }
}
function renameCurrentChat() {//重命名当前对话
    if (!currentChatId || !currentChatOwned) return;
    const activeTitleSpan = document.querySelector(`.history-item[data-id="${currentChatId}"] .history-title`);
    const currentTitleDisplay = document.getElementById('currentChatTitleDisplay');
    renameHistoryChat(currentChatId, activeTitleSpan || currentTitleDisplay);
}
async function shareCurrentChat() {//公开当前对话并复制分享链接
    if (!currentChatId || !currentChatOwned) return;
    if (!confirm('分享后，任何获得链接的人都可以查看此对话。确定要继续吗？')) return;
    try {
        const response = await fetch('/api/gpt5_share', {
            method: 'POST',
            headers: {'Content-Type': 'application/json'},
            body: JSON.stringify({con_id: currentChatId, publish: true})
        });
        const result = await parseGpt5Json(response);
        if (result.ok !== true) throw new Error('分享失败');
        const shareUrl = new URL(window.location.href);
        shareUrl.search = '';
        shareUrl.searchParams.set('id', currentChatId);
        try {
            await navigator.clipboard.writeText(shareUrl.href);
            alert(`分享成功！链接已复制到剪贴板：\n${shareUrl.href}`);
        } catch (error) {
            alert(`分享成功！请手动复制以下链接：\n${shareUrl.href}`);
        }
    } catch (error) {
        alert(error.message || '请求错误，分享失败，请检查网络！');
    }
}
async function fetchGpt5History(id) {
    const response = await fetch('/api/gpt5_history_get', {
        method: 'POST',
        headers: {'Content-Type': 'application/json'},
        body: JSON.stringify({con_id: id})
    });
    return parseGpt5Json(response);
}

async function selectHistoryChat(id, updateUrl = true, owned = true) {//选择并载入历史对话
    if (id === currentChatId) return;
    const chat = resetChat(id, owned);
    changePending(chat, 1);
    if (updateUrl) updateUrlParam(id);
    document.querySelectorAll('.history-item').forEach(el => el.classList.toggle('active', el.dataset.id === id));
    const chatBox = document.getElementById('chatBox');
    chatBox.innerHTML = '<div class="history-loading">正在拉取聊天记录...</div>';
    closeMobileSidebar();

    try {
        const data = await fetchGpt5History(id);
        if (chat !== activeChat) return;
        currentChatFormat = normalizeModelFormat(data.format);
        updateModelCompatibilityWarning();
        if (currentChatFormat === 'responses') renderResponsesHistory(data);
        else if (currentChatFormat === 'claude') renderClaudeHistory(data);
        else if (currentChatFormat === 'gemini') renderGeminiHistory(data);
        else renderGpt5History(data);
        
        renderMathAndCode(chatBox);
        scrollToBottom();

        const title = syncChatTitle(id, data.name);
        document.getElementById('currentChatTitleDisplay').textContent = owned ? title : `${title}（来自 ${data.ownername} 的分享）`;
        
        updateHeaderButtons();
    } catch (error) {
        if (chat !== activeChat) return;
        currentChatId = null;
        updateHeaderButtons();
        chatBox.innerHTML = '<div class="history-loading" style="color:red"></div>';
        chatBox.firstElementChild.textContent = error.message || '加载历史聊天失败，请重试！';
    } finally {
        changePending(chat, -1);
    }
}
async function deleteHistoryChat(id) {//删除历史对话
    if (!confirm("确定要删除这个对话记录吗？此操作无法撤销。")) return;
    try {
        if (await requestDeleteHistory(id)) {
            if (currentChatId === id) startNewChat();
            await loadUserHistory();
        } else alert("删除失败");
    } catch (error) {
        alert("请求失败，请检查网络！");
    }
}
async function requestDeleteHistory(id) {//调用单条删除接口，供单删和批量删除复用
    const response = await fetch('/api/gpt5_history_delete', {
        method: 'POST',
        headers: {'Content-Type': 'application/json'},
        body: JSON.stringify({con_id: id})
    });
    const result = await parseGpt5Json(response);
    return result.ok === true;
}
async function deleteSelectedHistory() {//批量删除已选择的历史对话
    const ids = [...selectedHistoryIds];
    if (ids.length === 0) return;
    if (!confirm(`确定要删除选中的 ${ids.length} 条对话记录吗？此操作无法撤销。`)) return;

    const deleteBtn = document.getElementById('historyBatchDeleteBtn');
    deleteBtn.disabled = true;
    deleteBtn.textContent = '删除中...';
    const failedIds = [];
    let deletedCurrentChat = false;
    try {
        for (const id of ids) {
            try {
                if (await requestDeleteHistory(id)) {
                    if (id === currentChatId) deletedCurrentChat = true;
                } else failedIds.push(id);
            } catch (error) {
                failedIds.push(id);
            }
        }
        if (deletedCurrentChat) startNewChat();
        await loadUserHistory();
        if (failedIds.length > 0) {
            alert(`已删除 ${ids.length - failedIds.length} 条，${failedIds.length} 条删除失败，请稍后重试。`);
        }
    } finally {
        deleteBtn.textContent = '删除';
        updateBatchDeleteControls();
    }
}
async function downloadFile(fileId, fileName) {//下载文件附件
    if (!fileId) {
        alert("该文件不支持下载（文件过大或未成功上传）");
        return;
    }
    try {
        const response = await fetch('/api/download_file', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({ file_id: fileId })
        });
        if (!response.ok) throw new Error("下载服务异常");
        
        const contentType = response.headers.get('content-type');
        if (contentType && contentType.includes('application/json')) {
            const errResult = await response.json();
            alert("下载失败: " + (errResult.error || "文件不存在或未找到"));
            return;
        }

        const blob = await response.blob();
        const url = window.URL.createObjectURL(blob);
        const a = document.createElement('a');
        a.href = url;
        a.download = fileName;
        document.body.appendChild(a);
        a.click();
        a.remove();
        window.URL.revokeObjectURL(url);
    } catch (error) {
        alert("下载文件失败: " + error.message);
    }
}
