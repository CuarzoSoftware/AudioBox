/*
 * AudioBox examples: CLAP plumbing their plug-ins share.
 *
 *  - EditQueue: parameter changes made in the user interface (main thread) on their way to the host,
 *    sent from process() or params.flush() as CLAP_EVENT_PARAM_VALUE and gesture events.
 *  - WriteAll() / ReadAll(): a state's bytes through CLAP's streams.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include <clap/clap.h>

#include <atomic>
#include <cstdint>
#include <string>

namespace AB
{

class EditQueue
{
public:
    enum Type : uint8_t { Begin, Value, End };

    void setHost(const clap_host_t *host, const clap_host_params_t *params) noexcept
    {
        m_host = host;
        m_hostParams = params;
    }

    /// Main thread. Dropped when nobody processes for a long while (the value is set anyway).
    void push(Type type, uint32_t param, double value) noexcept
    {
        const uint32_t head { m_head.load(std::memory_order_relaxed) };

        if (head - m_tail.load(std::memory_order_acquire) == Size)
            return;

        m_edits[head % Size] = { type, param, value };
        m_head.store(head + 1, std::memory_order_release);

        if (m_hostParams)
            m_hostParams->request_flush(m_host);
    }

    /// Whatever thread processes (or flushes).
    void send(const clap_output_events_t *out) noexcept
    {
        uint32_t tail { m_tail.load(std::memory_order_relaxed) };
        const uint32_t head { m_head.load(std::memory_order_acquire) };

        for (; tail != head; tail++)
        {
            const Edit &edit { m_edits[tail % Size] };

            if (edit.type == Value)
            {
                clap_event_param_value_t e {};
                e.header = { sizeof(e), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
                e.param_id = edit.param;
                e.note_id = e.port_index = e.channel = e.key = -1;
                e.value = edit.value;
                out->try_push(out, &e.header);
            }
            else
            {
                clap_event_param_gesture_t e {};
                e.header = { sizeof(e), 0, CLAP_CORE_EVENT_SPACE_ID,
                             uint16_t(edit.type == Begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN : CLAP_EVENT_PARAM_GESTURE_END), 0 };
                e.param_id = edit.param;
                out->try_push(out, &e.header);
            }
        }

        m_tail.store(tail, std::memory_order_release);
    }

private:
    struct Edit
    {
        Type type;
        uint32_t param;
        double value;
    };

    static constexpr uint32_t Size { 4096 };
    Edit m_edits[Size];
    std::atomic<uint32_t> m_head { 0 }, m_tail { 0 };
    const clap_host_t *m_host { nullptr };
    const clap_host_params_t *m_hostParams { nullptr };
};

inline bool WriteAll(const clap_ostream_t *stream, const std::string &data)
{
    size_t written { 0 };

    while (written < data.size())
    {
        const int64_t n { stream->write(stream, data.data() + written, data.size() - written) };

        if (n <= 0)
            return false;

        written += size_t(n);
    }

    return true;
}

inline bool ReadAll(const clap_istream_t *stream, std::string &data)
{
    char buffer[4096];

    for (;;)
    {
        const int64_t n { stream->read(stream, buffer, sizeof(buffer)) };

        if (n < 0)
            return false;

        if (n == 0)
            return true;

        data.append(buffer, size_t(n));
    }
}

}
