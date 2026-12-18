function responsesMessageText(item) {
    if (typeof item?.content === 'string') return item.content;
    if (!Array.isArray(item?.content)) return '';
    return item.content.map(part => part?.text || part?.refusal || '').filter(Boolean).join('\n');
}

function responsesReasoningText(item) {
    if (item?.type !== 'reasoning' || !Array.isArray(item.summary)) return '';
    return item.summary.map(part => part?.text || '').filter(Boolean).join('\n');
}

function isResponsesToolCall(item) {
    return item?.type === 'custom_tool_call' || item?.type === 'function_call';
}

function isResponsesToolOutput(item) {
    return item?.type === 'custom_tool_call_output' || item?.type === 'function_call_output';
}

function omitResponseToolDeclarations(key, value) {
    if (key === 'tools' && this.type === 'tool_search_output') return [];
    if (Array.isArray(value)) return value.filter(item => item?.type !== 'additional_tools');
    if (value?.type === 'additional_tools') return undefined;
    return value;
}

function responsesToolOutputText(item) {
    if (!item) return '';
    if (typeof item.output === 'string') return item.output;
    if (!Array.isArray(item.output)) return item.output == null ? '' : JSON.stringify(item.output, null, 2);
    return item.output.map(part => part?.text || part?.content || '')
        .filter(Boolean).join('') || JSON.stringify(item.output, null, 2);
}

function decodeExecStringLiteral(literal) {
    if (!literal) return '';
    if (literal[0] === '"') {
        try { return JSON.parse(literal); }
        catch (error) { /* 使用下面的宽松解码 */ }
    }
    return literal.slice(1, -1)
        .replace(/\\n/g, '\n')
        .replace(/\\r/g, '\r')
        .replace(/\\t/g, '\t')
        .replace(/\\([\\'"`])/g, '$1');
}

function extractExecCommands(item) {
    const input = item?.input ?? item?.arguments ?? '';
    if (input && typeof input === 'object') {
        if (typeof input.cmd === 'string') return [input.cmd];
        return [];
    }
    if (typeof input !== 'string' || !input.trim()) return [];
    try {
        const parsed = JSON.parse(input);
        if (typeof parsed?.cmd === 'string') return [parsed.cmd];
    } catch (error) {
        // functions.exec 的 input 通常是 JavaScript，不是 JSON。
    }
    const commands = [];
    const pattern = /\btools\.exec_command\s*\(\s*\{[\s\S]*?\bcmd\s*:\s*("(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|`(?:\\.|[^`\\])*`)/g;
    for (let match = pattern.exec(input); match; match = pattern.exec(input)) {
        commands.push(decodeExecStringLiteral(match[1]));
    }
    return commands;
}

function shortenToolCommand(command, maxLength = 120) {
    const line = command.trim().split('\n')[0].replace(/\s+/g, ' ');
    return line.length > maxLength ? `${line.slice(0, maxLength - 1)}…` : line;
}

function summarizeExecCommand(command) {
    const preview = shortenToolCommand(command);
    if (!preview) return null;
    if (/^git\s+diff\b/.test(preview)) return {title: 'Ran', detail: preview};

    const readsFile = /(?:^|[|;&]\s*)?(?:nl|sed|head|tail|cat)\b/.test(preview);
    if (readsFile) {
        const filePattern = /(?:[A-Za-z0-9_.-]+\/)*[A-Za-z0-9_.-]+\.(?:cpp|cc|c|h|hpp|js|ts|jsx|tsx|json|md|css|html|txt|py|rs|go|java|sh|ya?ml)\b/g;
        const files = [...new Set((preview.match(filePattern) || []).map(path => path.split('/').pop()))];
        if (files.length > 0) return {title: 'Explored', detail: `Read ${files.join(', ')}`};
    }
    if (/^(?:rg|find|ls|pwd|git\s+(?:status|log|show))\b/.test(preview)) {
        return {title: 'Explored', detail: preview};
    }
    return {title: 'Ran', detail: preview};
}

function responsesToolTrace(item) {
    const name = String(item?.name || '');
    if (!/(?:^|[._])exec$/i.test(name)) return '';
    const seen = new Set();
    const traces = [];
    extractExecCommands(item).forEach(command => {
        const trace = summarizeExecCommand(command);
        if (!trace) return;
        const key = `${trace.title}\n${trace.detail}`;
        if (seen.has(key)) return;
        seen.add(key);
        traces.push(trace);
    });
    return traces.map(trace => `${trace.title}: ${trace.detail}`).join('  •  ');
}

function renderResponsesHistory(data) {
    const chatBox = document.getElementById('chatBox');
    chatBox.innerHTML = '';
    currentResponsesInput = Array.isArray(data.content) ? data.content : [];
    const toolOutputs = new Map();
    currentResponsesInput.forEach((item, index) => {
        if (!isResponsesToolOutput(item)) return;
        const callId = item.call_id || '';
        if (!callId) return;
        if (!toolOutputs.has(callId)) toolOutputs.set(callId, []);
        toolOutputs.get(callId).push({item, index});
    });
    const renderedOutputIndexes = new Set();
    let pendingReasoning = '';
    currentResponsesInput.forEach((item, index) => {
        const reasoning = responsesReasoningText(item);
        if (reasoning) {
            pendingReasoning += `${pendingReasoning ? '\n' : ''}${reasoning}`;
            return;
        }
        let wrapper;
        if (item.role === 'user') {
            if (Array.isArray(item.content)) {
                let renderedParts = 0;
                item.content.forEach((part, partIndex) => {
                    const imageUrl = (part?.type === 'input_image' || part?.type === 'image_url')
                        ? part.image_url || part.url || ''
                        : '';
                    const text = part?.text || '';
                    if (!imageUrl && !text) return;
                    const partWrapper = imageUrl
                        ? renderUserMessage(`<!--IMAGE_ATTACHMENT:{"id":"","name":"历史图片"}-->${imageUrl}`)
                        : renderUserMessage(text);
                    bindResponseItem(partWrapper, index, partIndex, 1);
                    renderedParts++;
                });
                if (renderedParts > 0) return;
            }
            wrapper = renderUserMessage(responsesMessageText(item));
        } else if (item.role === 'assistant') {
            wrapper = renderAssistantMessage(responsesMessageText(item), pendingReasoning);
            pendingReasoning = '';
        } else if (isResponsesToolCall(item)) {
            const matches = item.call_id ? toolOutputs.get(item.call_id) || [] : [];
            const output = matches.find(entry => !renderedOutputIndexes.has(entry.index));
            if (output) renderedOutputIndexes.add(output.index);
            wrapper = renderToolCall(
                item,
                responsesToolOutputText(output?.item),
                pendingReasoning,
                responsesToolTrace(item)
            );
            pendingReasoning = '';
        } else if (isResponsesToolOutput(item) && !renderedOutputIndexes.has(index)) {
            wrapper = renderToolCall(
                {call_id: item.call_id, name: '工具输出'},
                responsesToolOutputText(item),
                pendingReasoning
            );
            pendingReasoning = '';
        } else return;
        bindResponseItem(wrapper, index);
    });
}

function readResponsesEvent(event, reply) {
    const type = event.type;
    reply.id = event.response?.id || event.response_id || reply.id;
    if (type === 'response.output_text.delta' || type === 'response.refusal.delta') {
        reply.text += event.delta || '';
    } else if (type === 'response.output_text.done') {
        reply.text ||= event.text || '';
    } else if (type === 'response.reasoning_summary_text.delta' || type === 'response.reasoning_text.delta') {
        reply.reasoning += event.delta || '';
    } else if (type === 'response.output_item.done' && event.item) {
        reply.items.push(event.item);
    } else if (type === 'response.completed') {
        reply.tokens = event.response?.usage?.output_tokens;
        if (!reply.items.length && Array.isArray(event.response?.output)) reply.items = event.response.output;
    }
}

function appendResponsesReply(reply) {
    if (reply.text && !reply.items.some(item => item.role === 'assistant')) {
        reply.items.push({role: 'assistant', content: reply.text});
    }
    for (const item of reply.items) {
        if (item.role === 'assistant') bindResponseItem(reply.wrapper, currentResponsesInput.length);
        currentResponsesInput.push(item);
    }
}
