#include "MeshBotFetch.h"
#if !MESHTASTIC_EXCLUDE_MESHBOT
#include "DebugConfiguration.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>

#if defined(ARCH_ESP32) && HAS_WIFI
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>

namespace meshbotfetch
{
namespace
{
enum State : int { Idle, Running, Done, Failed };
volatile int state = Idle;
// Heap, and only while a fetch needs them: RAM is tight enough on a T-Beam with BLE up that 4.6 KB
// of idle buffers made the phone handshake run out of memory. The body passes to poll()'s caller.
char *url = nullptr;
char *body = nullptr;
size_t bodyLen = 0;
Error failure = Other; // why the last fetch failed; set before state, which publishes it
int failStatus = 0;
constexpr size_t kMaxBody = 4095;

// Free 8-bit heap a fetch must leave room for before it starts. A TLS fetch (NOA) peaked at 59 KB on
// a T-Beam, plain HTTP at 10 KB. Starving the heap aborts whatever allocates next, not the fetch.
constexpr size_t kHeapForTls = 70 * 1024;
constexpr size_t kHeapForPlain = 20 * 1024;

Error fetchWith(WiFiClient &client)
{
    Error result = Other;
    HTTPClient http;
    http.setConnectTimeout(8000);
    http.setTimeout(15000); // the quake catalog sometimes takes longer than 8 s
    if (http.begin(client, url)) {
        const int code = http.GET();
        if (code == HTTP_CODE_OK || code == HTTP_CODE_NO_CONTENT) { // NOA answers 204 when nothing matches
            const String s = code == HTTP_CODE_OK ? http.getString() : String();
            // getString() returns what arrived before a drop; a short body is a failure, not an answer.
            const int expected = http.getSize();
            bodyLen = std::min((size_t)s.length(), kMaxBody);
            if (expected >= 0 && s.length() != (size_t)expected) {
                result = Dropped;
            } else if (!(body = (char *)malloc(bodyLen + 1))) {
                result = LowMemory;
            } else {
                memcpy(body, s.c_str(), bodyLen);
                body[bodyLen] = '\0';
                result = Ok;
            }
        } else {
            LOG_WARN("MeshBot fetch: HTTP %d", code);
            failStatus = code;
            // A TLS handshake that fails or times out also shows up as a refused connection.
            result = code > 0                                                                   ? HttpStatus
                     : code == HTTPC_ERROR_CONNECTION_REFUSED                                   ? CantConnect
                     : code == HTTPC_ERROR_READ_TIMEOUT                                         ? Timeout
                     : code == HTTPC_ERROR_CONNECTION_LOST || code == HTTPC_ERROR_NOT_CONNECTED ? Dropped
                                                                                                : Other;
        }
        http.end();
    }
    return result;
}

void fetchTask(void *tls)
{
    Error result;
    if (tls) {
        WiFiClientSecure client;
        // Public data, nothing secret sent, so no CA bundle to ship and keep current.
        client.setInsecure();
        client.setHandshakeTimeout(8); // seconds; the default 120 would hold the one fetch slot for 2 minutes
        result = fetchWith(client);
    } else {
        WiFiClient client;
        result = fetchWith(client);
    }
    free(url);
    url = nullptr;
    failure = result;
    state = result == Ok ? Done : Failed;
    vTaskDelete(nullptr);
}
} // namespace

Error begin(const char *u)
{
    if (state == Running)
        return Busy;
    if (!WiFi.isConnected())
        return NoWifi;
    // A result nobody collected (its job timed out) doesn't block the next fetch.
    free(body); // a result nobody collected
    body = nullptr;
    const bool tls = strncmp(u, "https:", 6) == 0;
    const size_t freeHeap = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    if (freeHeap < (tls ? kHeapForTls : kHeapForPlain)) {
        LOG_WARN("MeshBot fetch: %u bytes free, too little for %s", (unsigned)freeHeap, tls ? "TLS" : "HTTP");
        return LowMemory;
    }
    if (!(url = strdup(u)))
        return LowMemory;
    failStatus = 0;
    state = Running;
    // TLS needs a deep stack; the task lives only for one request.
    if (xTaskCreate(fetchTask, "meshbotFetch", (tls ? 12 : 6) * 1024, (void *)tls, 1, nullptr) != pdPASS) {
        free(url);
        url = nullptr;
        state = Idle;
        return LowMemory;
    }
    return Ok;
}

int poll(const char **b, size_t *len, Error *err, int *status)
{
    const int s = state;
    if (s == Running)
        return 0;
    state = Idle;
    if (s != Done) {
        *err = s == Failed ? failure : Other;
        *status = failStatus;
        return -1;
    }
    *b = body;
    *len = bodyLen;
    body = nullptr; // the caller frees it
    return 1;
}

} // namespace meshbotfetch

#else

namespace meshbotfetch
{
Error begin(const char *)
{
    return Other;
}
int poll(const char **, size_t *, Error *err, int *status)
{
    *err = Other;
    *status = 0;
    return -1;
}
} // namespace meshbotfetch

#endif
#endif
