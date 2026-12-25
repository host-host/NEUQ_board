(() => {
    const byId = id => document.getElementById(id);
    const model = byId('model'), provider = byId('provider'), submit = byId('submit');
    const page = new URL(location.href);
    let account, catalog, busy = false;

    async function request(path, options) {
        const response = await fetch(path, options);
        const data = await response.json().catch(() => null);
        if (!response.ok || !data || (data.error && !data.status)) {
            throw new Error(data?.error?.message || data?.error || `请求失败（HTTP ${response.status}）`);
        }
        return data;
    }

    function channels(entry) {
        const allowed = id => catalog.provider[id] && (account.admin || catalog.provider[id].public);
        return (entry?.provider || []).filter(id => id === 'auto' ? entry.auto?.provider?.some(allowed) : allowed(id));
    }

    function updatePrice() {
        submit.disabled = busy || !model.value || !provider.value;
        if (!provider.value) {
            byId('price').textContent = '';
            byId('rates').hidden = true;
            byId('resolutions').replaceChildren();
            return;
        }
        const entry = catalog.model[model.value];
        const channel = provider.value === 'auto' ? entry?.auto : catalog.provider[provider.value];
        const price = {...entry?.price, ...channel?.price};
        const rates = price.format === 'openrouter' ? {...entry.price?.rates, ...channel?.price?.rates} : {};
        const multiplier = Number.isFinite(price.multiply) ? price.multiply : 1;
        const rateMultiplier = multiplier / (price.dollar === true ? 1 : 7);
        const options = Object.entries(rates).filter(([, rate]) => Number.isFinite(rate))
            .map(([resolution, rate]) => [resolution, Number((rate * rateMultiplier).toPrecision(3))]);
        byId('resolutions').replaceChildren(...options.map(([resolution]) => new Option(resolution, resolution)));
        byId('rates').hidden = !options.length;
        byId('rates').textContent = options.length ? `参考单价：${options.map(([resolution, rate]) => `${resolution} ¥${rate}/秒`).join(' · ')}。实际费用以用量为准。` : '';
        const amount = price.input * multiplier;
        const resolution = byId('resolution').value.trim().toLowerCase();
        const rate = options.find(([name]) => name.toLowerCase() === resolution)?.[1];
        const duration = byId('duration').valueAsNumber;
        if (Number.isFinite(rate)) {
            byId('price').textContent = duration > 0 ? `预估 ¥${(duration * rate).toFixed(2)}` : `参考 ¥${rate}/秒`;
        } else if (price.format === 'openrouter') {
            byId('price').textContent = multiplier === 0 ? '免费' : options.length ? '选择分辨率查看预估' : '按实际用量计费';
        } else {
            byId('price').textContent = price.format === 'per' && Number.isFinite(amount)
                ? `¥${Number(amount.toPrecision(8))}/次` : '请在控制台确认价格';
        }
    }

    function updateChannels() {
        const ids = channels(catalog.model[model.value]);
        provider.replaceChildren(...ids.map(id => new Option(id, id)));
        const saved = account.selected_provider?.[model.value];
        if (saved === 'ban') {
            provider.prepend(new Option('禁止调用', ''));
            provider.value = '';
        } else if (ids.includes(saved)) provider.value = saved;
        updatePrice();
    }

    function setBusy(value) {
        busy = value;
        for (const field of byId('videoForm').elements) field.disabled = busy;
        submit.textContent = busy ? '等待任务完成…' : '生成视频';
        updatePrice();
    }

    function showResult(job) {
        const status = byId('status'), detail = byId('detail');
        if (job.status === 'pending' || job.status === 'in_progress') {
            status.textContent = job.status === 'pending' ? '等待生成…' : '正在生成视频…';
            detail.textContent = Number.isFinite(job.progress) ? `进度 ${job.progress}%` : '可保存本页地址，稍后回来查看。';
            return false;
        }
        if (job.status !== 'completed' || (job.expires_at && job.expires_at * 1000 <= Date.now())) {
            const labels = {cancelled: '任务已取消', failed: '生成失败', expired: '视频已过期', completed: '视频已过期'};
            status.textContent = labels[job.status] || '未识别的视频任务状态';
            detail.textContent = job.error?.message || job.error || '';
        } else {
            status.textContent = '生成完成';
            const link = job.urls?.[0];
            if (typeof link === 'string' && link.startsWith('https://')) {
                byId('player').src = byId('download').href = link;
                byId('player').hidden = byId('download').hidden = false;
                detail.textContent = job.expires_at ? `请在 ${new Date(job.expires_at * 1000).toLocaleString()} 前下载。` : '请及时下载保存。';
            } else detail.textContent = '未返回可用的视频链接，请保留任务号联系管理员。';
        }
        return true;
    }

    async function poll(id) {
        setBusy(true);
        byId('resume').hidden = true;
        byId('job').textContent = `任务号：${id}`;
        try {
            for (;;) {
                const job = await request(`/api/v1/videos/${encodeURIComponent(id)}`, {
                    headers: {Authorization: `Bearer ${account.api_key}`}, cache: 'no-store'
                });
                if (showResult(job)) break;
                await new Promise(resolve => setTimeout(resolve, 5000));
            }
        } catch (error) {
            byId('status').textContent = '查询中断，不需要重新生成';
            byId('detail').textContent = error.message;
            byId('resume').hidden = false;
        } finally {
            setBusy(false);
        }
    }

    byId('videoForm').addEventListener('submit', async event => {
        event.preventDefault();
        if (busy || submit.disabled) return;
        const body = {
            model: model.value, nit_web_provider: provider.value,
            prompt: byId('prompt').value.trim(), duration: byId('duration').valueAsNumber
        };
        if (!body.prompt) return byId('prompt').focus();
        if (byId('resolution').value.trim()) body.resolution = byId('resolution').value.trim();
        if (byId('ratio').value.trim()) body.aspect_ratio = byId('ratio').value.trim();
        if (byId('audio').value) body.generate_audio = byId('audio').value === 'yes';
        const frames = ['first_frame', 'last_frame'].filter(type => byId(type).value).map(type => ({
            type: 'image_url', frame_type: type, image_url: {url: byId(type).value}
        }));
        if (frames.length) body.frame_images = frames;
        const pricing = [byId('price').textContent, byId('rates').textContent].filter(Boolean).join('\n');
        if (!confirm(`将提交一次付费视频生成任务。\n${body.model} · ${provider.value} · ${body.duration} 秒 · ${body.resolution || '默认分辨率'}\n${pricing}\n确认生成？`)) return;
        setBusy(true);
        byId('player').pause();
        byId('player').hidden = byId('download').hidden = byId('resume').hidden = true;
        byId('job').textContent = byId('detail').textContent = '';
        byId('status').textContent = '正在提交，请勿刷新…';
        try {
            const job = await request('/api/v1/videos', {
                method: 'POST', body: JSON.stringify(body),
                headers: {'Content-Type': 'application/json', Authorization: `Bearer ${account.api_key}`}
            });
            if (!job.id) throw new Error('未收到任务号');
            page.searchParams.set('model', body.model);
            page.searchParams.set('job', job.id);
            history.replaceState(null, '', page);
            await poll(job.id);
        } catch (error) {
            byId('status').textContent = '未确认提交成功，请勿重复提交';
            byId('detail').textContent = error.message;
            setBusy(false);
        }
    });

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

    async function loadAccount() {
        let data = normalizeAccountData(await request('/api/gpt5_apikey', {method: 'POST', body: '{}'}));
        let keys = Array.isArray(data?.keys) ? data.keys : [];
        if (!keys.length) {
            data = normalizeAccountData(await request('/api/gpt5_apikey', {method: 'POST', body: JSON.stringify({create: true})}));
            keys = Array.isArray(data?.keys) ? data.keys : [];
        }
        const chosen = pickWebApiKey(keys);
        if (!chosen) throw new Error('服务器没有返回有效的 API Key');
        data.api_key = chosen.key;
        data.selected_provider = chosen.providers || {};
        return data;
    }

    async function init() {
        const user = await request('/api/user');
        byId('account').textContent = user.name || '未登录';
        byId('login').hidden = Boolean(user.name);
        if (!user.name) {
            byId('price').textContent = '请先登录';
            return;
        }
        [account, catalog] = await Promise.all([
            loadAccount(),
            request('/api/gpt5_model_list', {method: 'POST'})
        ]);
        for (const [name, entry] of Object.entries(catalog.model)) {
            if (entry.format?.includes('video') && channels(entry).length) model.add(new Option(name, name));
        }
        const selected = page.searchParams.get('model');
        if ([...model.options].some(option => option.value === selected)) model.value = selected;
        if (!model.value) byId('notice').textContent = '当前账户暂无可用的视频模型。';
        updateChannels();
        model.addEventListener('change', updateChannels);
        provider.addEventListener('change', updatePrice);
        byId('duration').addEventListener('input', updatePrice);
        byId('resolution').addEventListener('input', updatePrice);
        byId('resume').addEventListener('click', () => poll(page.searchParams.get('job')));
        if (page.searchParams.get('job')) await poll(page.searchParams.get('job'));
    }

    init().catch(error => {
        byId('price').textContent = '加载失败';
        byId('notice').textContent = error.message;
    });
})();
