(function () {
    'use strict';

    const form = document.getElementById('drawForm');
    const prompt = document.getElementById('prompt');
    const promptCount = document.getElementById('promptCount');
    const promptLabel = document.getElementById('promptLabel');
    const generationPlaceholder = prompt.placeholder;
    const sourceImageInput = document.getElementById('sourceImageInput');
    const sourceImagePreview = document.getElementById('sourceImagePreview');
    const sourceImageStatus = document.getElementById('sourceImageStatus');
    const model = document.getElementById('model');
    const provider = document.getElementById('provider');
    const providerInfo = document.getElementById('providerInfo');
    const providerPrice = document.getElementById('providerPrice');
    const providerLatency = document.getElementById('providerLatency');
    const providerVisibility = document.getElementById('providerVisibility');
    const providerSuccessRate = document.getElementById('providerSuccessRate');
    const providerStatsStatus = document.getElementById('providerStatsStatus');
    const providerStatus = document.getElementById('providerStatus');
    const aspectRatio = document.getElementById('aspectRatio');
    const customRatioFields = document.getElementById('customRatioFields');
    const customWidth = document.getElementById('customWidth');
    const customHeight = document.getElementById('customHeight');
    const quality = document.getElementById('quality');
    const background = document.getElementById('background');
    const extraJson = document.getElementById('extraJson');
    const generateButton = document.getElementById('generateButton');
    const generateLabel = document.getElementById('generateLabel');
    const clearButton = document.getElementById('clearButton');
    const formMessage = document.getElementById('formMessage');
    const accountText = document.getElementById('accountText');
    const loginLink = document.getElementById('loginLink');
    const loginNotice = document.getElementById('loginNotice');
    const logoutButton = document.getElementById('logoutButton');
    const accessStatus = document.getElementById('accessStatus');
    const resultState = document.getElementById('resultState');
    const resultMeta = document.getElementById('resultMeta');
    const imageGrid = document.getElementById('imageGrid');
    const rawDetails = document.getElementById('rawResponseDetails');
    const rawResponse = document.getElementById('rawResponse');
    const copyRequestButton = document.getElementById('copyRequestButton');
    const requestSection = document.getElementById('requestPreviewSection');
    const requestPreview = document.getElementById('requestPreview');
    const requestStatus = document.getElementById('requestStatus');

    let siteApiKey = '';
    let latestRequest = null;
    let sourceImages = [];
    let sourceImageLoading = false;
    let isSubmitting = false;
    let accessAllowed = false;
    let accountLoading = false;
    let accountData = null;
    let modelConfig = null;
    let providerSaving = false;
    let stabilityRequestId = 0;
    const STABILITY_BUCKETS = 3 * 24 * 4;
    const STABILITY_BUCKET_MS = 15 * 60 * 1000;
    const CNY_PER_MILLION_CREDITS = 0.3;
    const priceSummaryFormat = new Intl.NumberFormat('zh-CN', {maximumSignificantDigits: 3});
    const priceDetailFormat = new Intl.NumberFormat('zh-CN', {maximumFractionDigits: 7});

    function setMessage(message, type) {
        formMessage.textContent = message || '';
        formMessage.className = `hint${type ? ` ${type}` : ''}`;
    }

    function setAccess(allowed, message) {
        accessAllowed = allowed;
        syncFormState();
        accessStatus.textContent = allowed ? '可用' : '暂不可用';
        accessStatus.className = `status-pill ${allowed ? 'ok' : 'error'}`;
        if (message) setMessage(message, allowed ? 'success' : 'error');
    }

    function setModelState(message) {
        const option = document.createElement('option');
        option.value = '';
        option.textContent = message;
        model.replaceChildren(option);
        model.disabled = true;
        renderProviders();
    }

    function providerConfig(name, id) {
        const config = modelConfig?.model?.[name];
        return id === 'auto' ? config?.auto : modelConfig?.provider?.[id];
    }

    function providerAvailable(name, id) {
        if (id !== 'auto') {
            const config = providerConfig(name, id);
            return config && (accountData?.admin === true || config.public === true);
        }
        const providers = modelConfig?.model?.[name]?.auto?.provider;
        return Array.isArray(providers) && providers.some(providerId => {
            const config = modelConfig?.provider?.[providerId];
            return config && (accountData?.admin === true || config.public === true);
        });
    }

    function availableProviders(name) {
        const ids = modelConfig?.model?.[name]?.provider;
        return Array.isArray(ids) ? ids.filter(id => providerAvailable(name, id)) : [];
    }

    async function loadModels() {
        try {
            const response = await fetch('/api/gpt5_model_list', {method: 'POST'});
            const {data: config} = await readJson(response);
            if (!config?.model || typeof config.model !== 'object' || Array.isArray(config.model)) {
                throw new Error('无法读取模型列表');
            }
            modelConfig = config;
            model.replaceChildren();
            for (const [name, entry] of Object.entries(config.model)) {
                if (!Array.isArray(entry?.format) || !entry.format.includes('image') || (!availableProviders(name).length && !accountData?.selected_provider?.[name])) continue;
                const option = document.createElement('option');
                option.value = name;
                option.textContent = name;
                model.appendChild(option);
            }
            if (!model.options.length) {
                setModelState('暂无可用图像模型');
                return false;
            }
            model.disabled = false;
            renderProviders();
            return true;
        } catch (error) {
            setModelState('模型列表加载失败');
            throw error;
        }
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

    function selectedProviderPrice(name, id) {
        return mergePrice(modelConfig?.model?.[name]?.price, providerConfig(name, id)?.price);
    }

    function formatProviderPrice(price, compact = false) {
        const factor = Number.isFinite(price.multiply) ? price.multiply : 1;
        const format = amount => `¥${(compact ? priceSummaryFormat : priceDetailFormat).format(amount)}`;
        if (price.format === 'per' || price.format === 'token') {
            const amount = price.input * factor;
            if (!Number.isFinite(price.input) || !Number.isFinite(amount) || amount < 0) return '价格未配置';
            if (price.format === 'token') return `${format(amount)}/M tokens`;
            const charge = Math.ceil(amount / CNY_PER_MILLION_CREDITS * 1000000);
            return `${format(charge / 1000000 * CNY_PER_MILLION_CREDITS)}/次`;
        }
        if (!['normal', 'deepseek', 'lengthdouble'].includes(price.format)) return '价格未配置';
        const input = price.input * factor, output = price.output * factor;
        if (!Number.isFinite(input) || !Number.isFinite(output) || input < 0 || output < 0) return '价格未配置';
        const tiered = price.format === 'lengthdouble' || price.format === 'deepseek';
        return `${format(input)}/${format(output)} per 1M${tiered ? '（分档计费）' : ''}`;
    }

    function formatAverage(total, count) {
        const value = Number(total) / Number(count);
        return Number(count) > 0 && Number(total) >= 0 && Number.isFinite(value)
            ? new Intl.NumberFormat('zh-CN', {maximumFractionDigits: 2}).format(value) : '--';
    }

    function renderProviders(saved = accountData?.selected_provider?.[model.value]) {
        const ids = availableProviders(model.value);
        provider.replaceChildren();
        for (const id of ids) {
            const option = document.createElement('option');
            option.value = id;
            option.textContent = `${id} · ${formatProviderPrice(selectedProviderPrice(model.value, id), true)}`;
            provider.appendChild(option);
        }
        if (!ids.length || (saved && !ids.includes(saved))) {
            const option = document.createElement('option');
            option.value = '';
            option.textContent = saved === 'ban' ? '禁止调用' : saved || '暂无可用 Provider';
            option.disabled = true;
            provider.prepend(option);
            provider.value = '';
        } else {
            provider.value = saved || ids[0];
        }
        providerInfo.hidden = !provider.value;
        if (provider.value) {
            const config = providerConfig(model.value, provider.value);
            const price = selectedProviderPrice(model.value, provider.value);
            providerPrice.textContent = formatProviderPrice(price);
            providerPrice.title = price.format === 'per' ? '每次请求的人民币费用'
                : price.format === 'token' ? '每百万总 Token 的人民币价格'
                    : '输入 / 输出价格，单位为元/百万 Token；分项价格见控制台模型广场';
            providerVisibility.textContent = provider.value === 'auto'
                ? '自动选择可用 Provider'
                : config.public === true ? '公开' : '仅管理员';
        }
        syncFormState();
        loadProviderStability();
    }

    async function saveProvider() {
        if (providerSaving || isSubmitting || accountLoading || !provider.value) return;
        const selectedModel = model.value;
        const selectedProvider = provider.value;
        if (accountData?.selected_provider?.[selectedModel] === 'ban') return renderProviders(selectedProvider);
        providerSaving = true;
        providerStatus.className = 'hint provider-status';
        providerStatus.textContent = '正在保存 Provider...';
        syncFormState();
        try {
            const response = await fetch('/api/gpt5_apikey', {
                method: 'POST',
                credentials: 'same-origin',
                headers: {'Content-Type': 'application/json'},
                body: JSON.stringify({change_provider: {apikey: siteApiKey, model: selectedModel, provider: selectedProvider}})
            });
            const {data: raw} = await readJson(response);
            const data = normalizeAccountData(raw);
            const chosen = Array.isArray(data?.keys) ? data.keys.find(item => item.key === siteApiKey) : null;
            if (chosen) {
                accountData = data;
                accountData.selected_provider = chosen.providers || {};
            }
            if (chosen?.providers?.[selectedModel] !== selectedProvider) throw new Error('Provider 未保存，请重试');
            providerStatus.textContent = 'Provider 已保存';
        } catch (error) {
            providerStatus.className = 'hint provider-status error';
            providerStatus.textContent = error.message || 'Provider 保存失败';
        } finally {
            providerSaving = false;
            renderProviders();
        }
    }

    function renderProviderStability(raw) {
        const values = raw?.buckets || [];
        const now = Math.floor(Date.now() / STABILITY_BUCKET_MS);
        let stable = 0, total = 0;
        for (let offset = 0; offset < 96; offset++) {
            const index = ((now - offset) % STABILITY_BUCKETS + STABILITY_BUCKETS) % STABILITY_BUCKETS;
            stable += Number(values[index * 2]) || 0;
            total += Number(values[index * 2 + 1]) || 0;
        }
        const rate = total ? Math.max(0, Math.min(100, stable / total * 100)) : null;
        providerSuccessRate.textContent = rate === null ? '--' : `${Number(rate.toFixed(1))}%`;
        providerSuccessRate.title = total ? `${stable} / ${total}` : '暂无请求数据';
        providerLatency.textContent = formatAverage(raw?.latency, raw?.latency_n);
    }

    async function loadProviderStability() {
        const requestId = ++stabilityRequestId;
        renderProviderStability(null);
        providerStatsStatus.textContent = '';
        if (!model.value || !provider.value) return;
        const key = `${model.value}_${provider.value}`;
        providerStatsStatus.textContent = '正在加载统计...';
        try {
            const response = await fetch('/api/gpt5_askstable', {
                method: 'POST',
                headers: {'Content-Type': 'application/json'},
                body: JSON.stringify([key])
            });
            const {data} = await readJson(response);
            if (requestId !== stabilityRequestId) return;
            renderProviderStability(data?.[key]);
            providerStatsStatus.textContent = data?.[key] ? '' : '暂无统计数据';
        } catch (_) {
            if (requestId === stabilityRequestId) providerStatsStatus.textContent = '统计暂不可用';
        }
    }

    function syncCustomRatio() {
        const custom = aspectRatio.value === 'custom';
        customRatioFields.hidden = !custom;
        for (const input of [customWidth, customHeight]) {
            input.disabled = !custom;
            input.required = custom;
        }
    }

    function selectedAspectRatio() {
        if (aspectRatio.value !== 'custom') return aspectRatio.value;
        const width = Number(customWidth.value);
        const height = Number(customHeight.value);
        if (!Number.isSafeInteger(width) || width <= 0 || !Number.isSafeInteger(height) || height <= 0) {
            throw new Error('自定义宽高比的宽和高必须为正整数');
        }
        return `${width}:${height}`;
    }

    async function readJson(response) {
        const text = await response.text();
        let data = null;
        try { data = text ? JSON.parse(text) : {}; } catch (_) { data = null; }
        if (!response.ok || data?.error) {
            const detail = data?.error?.message || (typeof data?.error === 'string' ? data.error : '') || text || `请求失败（HTTP ${response.status}）`;
            const error = new Error(detail);
            error.status = response.status;
            error.raw = text;
            throw error;
        }
        return {data, text};
    }

    function pickWebApiKey(keys) {
        const chosen = keys[0];
        if (chosen && typeof chosen.key === 'string' && chosen.key.startsWith('sk-')) return chosen;
        return null;
    }

    function normalizeAccountData(data) {
        if (!data || typeof data !== 'object' || Array.isArray(data) || Array.isArray(data.keys)) return data;
        const map = data.key && typeof data.key === 'object' && !Array.isArray(data.key) ? data.key : {};
        const names = data.names && typeof data.names === 'object' && !Array.isArray(data.names) ? data.names : {};
        return {...data, keys: Object.entries(map).map(([key, providers]) => ({
            key,
            name: typeof names[key] === 'string' ? names[key] : '',
            providers: providers && typeof providers === 'object' && !Array.isArray(providers) ? providers : {}
        }))};
    }

    async function fetchAccount(body) {
        const response = await fetch('/api/gpt5_apikey', {
            method: 'POST',
            credentials: 'same-origin',
            headers: {'Content-Type': 'application/json'},
            body: JSON.stringify(body)
        });
        const {data} = await readJson(response);
        return normalizeAccountData(data);
    }

    async function ensureAccountData() {
        let data = await fetchAccount({});
        let keys = Array.isArray(data?.keys) ? data.keys : [];
        if (!keys.length) {
            data = await fetchAccount({create: true});
            keys = Array.isArray(data?.keys) ? data.keys : [];
        }
        const chosen = pickWebApiKey(keys);
        if (!chosen) throw new Error('服务器没有返回有效的站内 API Key');
        data.selected_provider = chosen.providers || {};
        return {data, chosen};
    }

    async function loadAccount() {
        accountLoading = true;
        siteApiKey = '';
        accountData = null;
        modelConfig = null;
        providerStatus.textContent = '';
        setModelState('正在加载模型...');
        setAccess(false);
        try {
            const userResponse = await fetch('/api/user', {credentials: 'same-origin'});
            if (!userResponse.ok) throw new Error(`账户读取失败（HTTP ${userResponse.status}）`);
            const user = await userResponse.json();
            loginLink.hidden = Boolean(user?.name);
            loginNotice.hidden = Boolean(user?.name);
            logoutButton.hidden = !user?.name;
            if (!user?.name) {
                accountText.textContent = '未登录';
                setModelState('请先登录');
                setAccess(false, '请先登录后生成或编辑图片。');
                return;
            }
            accountText.textContent = user.admin === true ? `${user.name} · 管理员` : `${user.name} · 普通用户`;
            const {data, chosen} = await ensureAccountData();
            accountData = data;
            if (!await loadModels()) {
                setAccess(false, '暂无可用图像模型');
                return;
            }
            siteApiKey = chosen.key;
            setAccess(true, '权限检查通过，可以开始生成。');
        } catch (error) {
            accountText.textContent = '状态读取失败';
            loginLink.hidden = !logoutButton.hidden;
            loginNotice.hidden = loginLink.hidden;
            if (!model.value) setModelState('加载失败');
            setAccess(false, error.message || '无法读取登录状态');
        } finally {
            accountLoading = false;
            syncFormState();
        }
    }

    async function logout() {
        if (isSubmitting || accountLoading || providerSaving) return;
        accountLoading = true;
        logoutButton.textContent = '退出中…';
        syncFormState();
        try {
            const response = await fetch('/api/logout', {method: 'POST', credentials: 'same-origin'});
            if (!response.ok) throw new Error(`退出失败（HTTP ${response.status}）`);
            await loadAccount();
        } catch (error) {
            setMessage(error.message || '退出失败，请重试。', 'error');
        } finally {
            accountLoading = false;
            logoutButton.textContent = '退出';
            syncFormState();
        }
    }

    function updateCount() {
        promptCount.textContent = String(prompt.value.length);
    }

    function syncFormState() {
        const busy = accountLoading || isSubmitting || providerSaving;
        model.disabled = busy || !model.value;
        provider.disabled = busy || !availableProviders(model.value).length;
        generateButton.disabled = !accessAllowed || busy || sourceImageLoading || !model.value || !provider.value;
        logoutButton.disabled = busy;
        sourceImageInput.disabled = isSubmitting;
        sourceImagePreview.querySelectorAll('button').forEach(button => {
            button.disabled = isSubmitting;
        });
        clearButton.disabled = isSubmitting || providerSaving;
        imageGrid.querySelectorAll('[data-edit-image]').forEach(button => {
            button.disabled = isSubmitting || sourceImageLoading;
        });
        promptLabel.textContent = sourceImages.length ? '修改要求' : '提示词';
        prompt.placeholder = sourceImages.length
            ? sourceImages.length > 1
                ? '例如：保留图 1 的人物，使用图 2 的背景，统一成暖色灯光'
                : '例如：保留人物和构图，把背景改成雨后的校园，使用暖色灯光'
            : generationPlaceholder;
        if (!isSubmitting) {
            generateLabel.textContent = sourceImageLoading ? '读取图片中…' : sourceImages.length ? '编辑图片' : '生成图片';
        }
    }

    function setSourceStatus(message, error = false) {
        sourceImageStatus.textContent = message;
        sourceImageStatus.className = error ? 'hint error' : 'hint';
    }

    function readAsDataUrl(file) {
        return new Promise((resolve, reject) => {
            const reader = new FileReader();
            reader.onload = () => resolve(reader.result);
            reader.onerror = () => reject(new Error('图片读取失败'));
            reader.onabort = () => reject(new Error('图片读取已取消'));
            reader.readAsDataURL(file);
        });
    }

    function sourceReadyMessage() {
        if (sourceImageLoading) return '正在读取图片…';
        return sourceImages.length ? `已添加 ${sourceImages.length} 张原图，请输入修改要求。` : '';
    }

    function renderSourceImages() {
        const fragment = document.createDocumentFragment();
        sourceImages.forEach((source, index) => {
            const item = document.createElement('div');
            item.className = 'source-image-item';
            const image = document.createElement(source.dataUrl ? 'img' : 'span');
            if (source.dataUrl) {
                image.src = source.dataUrl;
                image.alt = `原图 ${index + 1}`;
            } else {
                image.className = 'source-image-pending';
                image.textContent = '读取中…';
            }
            const info = document.createElement('div');
            info.className = 'source-image-info';
            const name = document.createElement('span');
            name.textContent = `图 ${index + 1} · ${source.name}`;
            name.title = name.textContent;
            const remove = document.createElement('button');
            remove.type = 'button';
            remove.className = 'text-button';
            remove.textContent = '移除';
            remove.setAttribute('aria-label', `移除原图 ${index + 1}`);
            remove.addEventListener('click', () => {
                if (isSubmitting) return;
                sourceImages = sourceImages.filter(image => image !== source);
                renderSourceImages();
                setSourceStatus(sourceReadyMessage());
            });
            info.append(name, remove);
            item.append(image, info);
            fragment.appendChild(item);
        });
        sourceImagePreview.replaceChildren(fragment);
        sourceImagePreview.hidden = !sourceImages.length;
        sourceImageLoading = sourceImages.some(image => !image.dataUrl);
        syncFormState();
    }

    async function addSourceImages(entries) {
        if (isSubmitting || !entries.length) return false;
        const pending = entries.map(entry => ({...entry, dataUrl: ''}));
        sourceImages.push(...pending);
        renderSourceImages();
        setSourceStatus(sourceReadyMessage());
        const results = await Promise.allSettled(pending.map(async entry => {
            const dataUrl = await entry.load();
            if (typeof dataUrl !== 'string' || !dataUrl.startsWith('data:image/')) throw new Error('无效的图片');
            const picture = new Image();
            picture.src = dataUrl;
            await picture.decode();
            return dataUrl;
        }));
        if (!pending.some(image => sourceImages.includes(image))) return false;
        const errors = [];
        let added = false;
        results.forEach((result, index) => {
            const image = pending[index];
            if (!sourceImages.includes(image)) return;
            if (result.status === 'fulfilled') {
                image.dataUrl = result.value;
                added = true;
            } else {
                sourceImages = sourceImages.filter(source => source !== image);
                errors.push(image.failureMessage);
            }
            delete image.load;
        });
        renderSourceImages();
        setSourceStatus(errors.length ? `${errors.join(' ')} ${sourceReadyMessage()}`.trim() : sourceReadyMessage(), errors.length > 0);
        return added;
    }

    function loadImageFiles(files) {
        return addSourceImages(Array.from(files, file => ({
            name: file.name || '粘贴的图片',
            load: () => {
                if (!file.type.startsWith('image/')) throw new Error('请选择图片文件');
                return readAsDataUrl(file);
            },
            failureMessage: `无法读取“${file.name || '粘贴的图片'}”，请重新选择图片文件。`
        })));
    }

    function clearSourceImages() {
        sourceImages = [];
        sourceImageInput.value = '';
        renderSourceImages();
        setSourceStatus('');
    }

    async function editResult(src, index) {
        const loaded = await addSourceImages([{
            name: `生成图片 ${index + 1}`,
            load: async () => {
                if (src.startsWith('data:image/')) return src;
                const response = await fetch(src, {credentials: 'omit', referrerPolicy: 'no-referrer'});
                if (!response.ok) throw new Error('图片下载失败');
                return readAsDataUrl(await response.blob());
            },
            failureMessage: '无法读取这张结果图，请先“打开 / 下载”保存，再选择图片上传。'
        }]);
        if (loaded) {
            prompt.focus();
            prompt.select();
        }
    }

    function createPayload() {
        const text = prompt.value.trim();
        if (!text) throw new Error('请先输入提示词');
        if (model.disabled || !model.value) throw new Error('请选择可用的图像模型');
        if (provider.disabled || !provider.value) throw new Error('请选择可用的 Provider');
        const payload = {
            model: model.value,
            prompt: text,
            aspect_ratio: selectedAspectRatio(),
            quality: quality.value,
            background: background.value
        };
        if (sourceImages.length) {
            payload.input_references = sourceImages.map(image => ({
                type: 'image_url',
                image_url: {url: image.dataUrl}
            }));
        }
        const extraText = extraJson.value.trim();
        if (extraText) {
            let extra;
            try { extra = JSON.parse(extraText); } catch (_) { throw new Error('附加 JSON 参数格式错误'); }
            if (!extra || Array.isArray(extra) || typeof extra !== 'object') throw new Error('附加 JSON 参数必须是对象');
            Object.assign(payload, extra);
        }
        payload.model = model.value;
        if (accountData?.selected_provider?.[model.value] === 'ban') payload.nit_web_provider = provider.value;
        return payload;
    }

    function showRequest(payload) {
        latestRequest = payload;
        requestSection.hidden = false;
        requestPreview.textContent = JSON.stringify(payload, (key, value) => {
            if (typeof value === 'string' && value.startsWith('data:image/') && value.length > 120) {
                return `${value.slice(0,80)}…（图片内容已缩略，共 ${value.length} 字符）`;
            }
            return value;
        }, 2);
        copyRequestButton.hidden = false;
    }

    function clearResult() {
        imageGrid.replaceChildren();
        rawDetails.hidden = true;
        rawDetails.open = false;
        rawResponse.textContent = '';
        resultState.hidden = false;
        resultState.innerHTML = '<p>还没有生成结果</p>';
        resultMeta.textContent = '提交请求后，图片会显示在这里';
    }

    function imageSource(item) {
        if (!item || typeof item !== 'object') return null;
        if (typeof item.url === 'string' && item.url) return item.url;
        if (typeof item.b64_json === 'string' && item.b64_json) return `data:image/png;base64,${item.b64_json}`;
        if (typeof item.base64 === 'string' && item.base64) return `data:image/png;base64,${item.base64}`;
        return null;
    }

    function renderImages(data) {
        const items = Array.isArray(data?.data) ? data.data : Array.isArray(data) ? data : [];
        const images = items.map(imageSource).filter(Boolean);
        imageGrid.replaceChildren();
        if (!images.length) {
            resultState.hidden = false;
            resultState.innerHTML = '<p class="no-image">请求已返回，但响应中没有识别到图片 URL 或 Base64。</p>';
            return 0;
        }
        resultState.hidden = true;
        images.forEach((src, index) => {
            const item = document.createElement('article');
            item.className = 'image-item';
            const image = document.createElement('img');
            image.src = src;
            image.alt = `生成图片 ${index + 1}`;
            image.loading = 'lazy';
            image.addEventListener('error', () => { image.alt = '图片加载失败'; });
            const actions = document.createElement('div');
            actions.className = 'image-actions';
            const label = document.createElement('span');
            label.className = 'image-label';
            label.textContent = `图片 ${index + 1}`;
            const download = document.createElement('a');
            download.href = src;
            download.download = `neuq-image-${Date.now()}-${index + 1}.png`;
            download.target = '_blank';
            download.rel = 'noopener';
            download.textContent = '打开 / 下载';
            const edit = document.createElement('button');
            edit.type = 'button';
            edit.className = 'text-button';
            edit.dataset.editImage = '';
            edit.textContent = '继续编辑';
            edit.disabled = isSubmitting || sourceImageLoading;
            edit.addEventListener('click', () => editResult(src, index));
            actions.append(label, download, edit);
            item.append(image, actions);
            imageGrid.appendChild(item);
        });
        return images.length;
    }

    async function submit(event) {
        event.preventDefault();
        if (isSubmitting || sourceImageLoading || accountLoading || providerSaving) return;
        if (!siteApiKey) return setMessage('没有可用的站内 API Key，请刷新页面重试。', 'error');
        let payload;
        try { payload = createPayload(); } catch (error) { return setMessage(error.message, 'error'); }
        showRequest(payload);
        const action = Array.isArray(payload.input_references) && payload.input_references.length ? '编辑' : '生成';
        isSubmitting = true;
        syncFormState();
        generateButton.classList.add('loading');
        generateLabel.textContent = `${action}中…`;
        setMessage('正在等待上游响应，请不要重复提交…');
        const started = performance.now();
        try {
            const response = await fetch('/api/v1/images/generations', {
                method: 'POST',
                credentials: 'same-origin',
                headers: {'Content-Type': 'application/json', 'Authorization': `Bearer ${siteApiKey}`},
                body: JSON.stringify(payload)
            });
            const {data, text} = await readJson(response);
            const elapsed = Math.round(performance.now() - started);
            rawResponse.textContent = text || JSON.stringify(data, null, 2);
            rawDetails.hidden = false;
            const amount = renderImages(data);
            rawDetails.open = !amount;
            resultMeta.textContent = `HTTP ${response.status} · ${elapsed} ms · 识别到 ${amount} 张图片`;
            requestStatus.textContent = `HTTP ${response.status} · ${elapsed} ms`;
            requestStatus.className = 'request-status ok';
            setMessage(amount ? `${action}成功，图片仅保留在当前页面。` : '接口返回成功，但未识别到图片字段。', amount ? 'success' : '');
        } catch (error) {
            const elapsed = Math.round(performance.now() - started);
            rawResponse.textContent = error.raw || error.message || String(error);
            rawDetails.hidden = false;
            rawDetails.open = true;
            resultState.hidden = false;
            resultState.innerHTML = `<p class="no-image">${action}失败</p><small>${escapeHtml(error.message || '未知错误')}</small>`;
            resultMeta.textContent = `${error.status ? `HTTP ${error.status}` : '请求错误'} · ${elapsed} ms`;
            requestStatus.textContent = error.status ? `HTTP ${error.status}` : '请求错误';
            requestStatus.className = 'request-status error';
            setMessage(error.message || `${action}失败`, 'error');
        } finally {
            isSubmitting = false;
            generateButton.classList.remove('loading');
            syncFormState();
        }
    }

    function escapeHtml(value) {
        const div = document.createElement('div');
        div.textContent = value;
        return div.innerHTML;
    }

    logoutButton.addEventListener('click', logout);
    model.addEventListener('change', () => {
        providerStatus.textContent = '';
        renderProviders();
    });
    provider.addEventListener('change', saveProvider);
    aspectRatio.addEventListener('change', syncCustomRatio);
    prompt.addEventListener('input', updateCount);
    sourceImageInput.addEventListener('change', () => {
        const files = Array.from(sourceImageInput.files);
        sourceImageInput.value = '';
        loadImageFiles(files);
    });
    document.addEventListener('paste', event => {
        if (isSubmitting || event.defaultPrevented) return;
        const files = Array.from(event.clipboardData?.items || [])
            .filter(item => item.kind === 'file' && item.type.startsWith('image/'))
            .map(item => item.getAsFile()).filter(Boolean);
        if (!files.length) return;
        event.preventDefault();
        loadImageFiles(files);
    });
    form.addEventListener('submit', submit);
    clearButton.addEventListener('click', () => {
        prompt.value = '';
        extraJson.value = '';
        quality.value = 'auto';
        background.value = 'auto';
        clearSourceImages();
        updateCount();
        latestRequest = null;
        requestSection.hidden = true;
        requestPreview.textContent = '';
        copyRequestButton.hidden = true;
        requestStatus.textContent = '';
        clearResult();
        if (siteApiKey) setMessage('已清空，可以输入新的提示词。');
    });
    copyRequestButton.addEventListener('click', async () => {
        if (!latestRequest) return;
        try {
            await navigator.clipboard.writeText(JSON.stringify(latestRequest, null, 2));
            copyRequestButton.textContent = '已复制';
            setTimeout(() => { copyRequestButton.textContent = '复制请求 JSON'; }, 1300);
        } catch (_) { setMessage('复制失败，请手动选择下方请求 JSON。', 'error'); }
    });

    updateCount();
    syncCustomRatio();
    loadAccount();
})();
