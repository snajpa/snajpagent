# SPDX-License-Identifier: GPL-2.0-only
"""The same burst of incremental output for both mobile displays."""
import json
import time


def stream(provider, handler, sequence):
    text = ''.join(f'Row {n:02d}. Stable response.\n' for n in range(45)) + 'Stream complete.'
    handler.send_response(200)
    handler.send_header('Content-Type', 'text/event-stream')
    handler.send_header('Connection', 'close')
    handler.end_headers()
    for event in provider.response_body(sequence, text).split('\n\n'):
        if 'event: response.output_text.delta\n' in event:
            data = json.loads(event.split('data: ', 1)[1])
            # A busy simulator host can round every short sleep up. Keep
            # all deltas but don't add that delay to every following one.
            deadline = time.monotonic()
            for i in range(0, len(text), 3):
                data['delta'] = text[i:i + 3]
                handler.wfile.write(provider.event(data['type'], data).encode())
                handler.wfile.flush()
                deadline += .012
                remaining = deadline - time.monotonic()
                if remaining > 0:
                    time.sleep(remaining)
        elif event:
            handler.wfile.write((event + '\n\n').encode())
    handler.close_connection = True
