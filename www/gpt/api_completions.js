function historyMessageText(content) {
    if (typeof content === 'string') return content;
    if (!Array.isArray(content)) return content == null ? '' : JSON.stringify(content);
    return content.map(part => typeof part === 'string' ? part : part?.text || '').filter(Boolean).join('\n');
}

function renderGpt5History(data) {
    const chatBox = document.getElementById('chatBox');
    chatBox.innerHTML = '';
    if (!Array.isArray(data.content)) return;
    data.content.forEach(msg => {
        if (msg.role === 'user') {
            if (!Array.isArray(msg.content)) renderUserMessage(historyMessageText(msg.content));
            else for (const part of msg.content) {
                if (part?.type === 'image_url' && part.image_url?.url) {
                    renderUserMessage(`<!--IMAGE_ATTACHMENT:{"id":"","name":"历史图片"}-->${part.image_url.url}`);
                } else if (part?.text) renderUserMessage(part.text);
                else if (typeof part === 'string') renderUserMessage(part);
            }
        } else if (msg.role === 'tool' || msg.role === 'function') {
            const wrapper = renderToolCall({name: msg.name || '工具输出'}, historyMessageText(msg.content));
            wrapper.completionMessage = msg;
        } else if (msg.role === 'assistant') {
            const text = historyMessageText(msg.content);
            const reasoning = typeof msg.reasoning_content === 'string' ? msg.reasoning_content : '';
            if (!text && (msg.tool_calls?.length || msg.function_call)) {
                const wrapper = renderToolCall({name: '工具调用', input: JSON.stringify(msg.tool_calls || msg.function_call, null, 2)}, '', reasoning);
                wrapper.completionMessage = msg;
                return;
            }
            const wrapper = renderAssistantMessage(text, reasoning);
            if (msg.tool_calls || msg.function_call) wrapper.completionCalls = {tool_calls: msg.tool_calls, function_call: msg.function_call};
            if (typeof msg.reasoning_content === 'string') wrapper.reasoningContent = reasoning;
        }
    });
}

function readCompletionsEvent(event, reply) {
    const delta = event.choices?.[0]?.delta;
    reply.id ||= event.id;
    reply.tokens = event.usage?.completion_tokens ?? reply.tokens;
    reply.text += delta?.content || '';
    reply.reasoning += delta?.reasoning_content || '';
}
