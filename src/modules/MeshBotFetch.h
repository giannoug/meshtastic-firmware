#pragma once
#include "configuration.h"
#if !MESHTASTIC_EXCLUDE_MESHBOT
#include <cstddef>

// One HTTPS GET at a time for MeshBot's weather and quake commands, run off the mesh thread. Real on
// ESP32 with WiFi; elsewhere begin() always refuses.
namespace meshbotfetch
{

// Why a fetch didn't start or didn't finish. BadBody is the caller's: the fetcher never reads the body.
enum Error : int { Ok, NoWifi, LowMemory, Busy, CantConnect, Timeout, Dropped, HttpStatus, BadBody, Other };

// Start a GET. Ok when it started, else why not.
Error begin(const char *url);

// 0 still running; 1 done, *body (NUL-terminated, empty for 204) is malloc'd and the caller must
// free() it; -1 failed or nothing started, with the reason in *err and the HTTP code (HttpStatus) in
// *status. A result is reported once.
int poll(const char **body, size_t *len, Error *err, int *status);

} // namespace meshbotfetch
#endif
