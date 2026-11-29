#pragma once
#include "configuration.h"
#if !MESHTASTIC_EXCLUDE_MESHBOT
#include <cstddef>
#include <cstdint>

// Pure helpers behind MeshBot's weather and quake commands: request URLs, response parsing and the reply
// text. No I/O, so the native tests cover them without WiFi.
namespace meshbotweb
{

enum class WeatherView : uint8_t { Today, Tomorrow, Week };

struct WeatherDay {
    char date[11]; // YYYY-MM-DD, local to the forecast point
    int code;      // WMO weather code
    float tmax, tmin;
    int pop; // max precipitation probability, %
    float rain, windMax;
    int windDir;
};

struct Forecast {
    float nowTemp, nowWind;
    int nowCode, nowDir;
    uint8_t days;
    WeatherDay day[7];
};

// "tmrw athens" / "week" / "athens" / "". place points into args, nullptr when there is none.
void parseWeatherArgs(const char *args, WeatherView &view, const char *&place);

// Open-Meteo forecast URL: current conditions plus 7 days in the point's own time zone.
bool weatherUrl(char *out, size_t outLen, double lat, double lon);

// Read the fields weatherUrl asks for. False when any is missing, as in an error body or a truncated one.
bool parseForecast(const char *json, Forecast &f);

// One reply line for the view, prefixed "<placeName>: " when placeName is given.
void formatWeather(const Forecast &f, WeatherView view, const char *placeName, char *out, size_t outLen);

// Emoji for a WMO weather code, "?" for one we don't map.
const char *wmoEmoji(int code);

struct QuakeQuery {
    uint8_t days = 2;
    float minMag = 3.0f;
};

// Options "<n>d" (n 1..7) and "M<mag>" (0..9) in any order, then an optional place, which place
// points at. False for a malformed option ("9d", "M10").
bool parseQuakeArgs(const char *args, QuakeQuery &q, const char *&place);

// NOA FDSN event query, plain-text format: within ~150 km of the point since days before nowUtc.
bool quakeUrl(char *out, size_t outLen, double lat, double lon, const QuakeQuery &q, uint32_t nowUtc);

// One "M4.1 38km SW · 3h ago · 10km" line per complete row of NOA's text body, joined with '\n',
// stopping before a line that would not fit. The "none found" sentence when no row parses. False when
// the body is neither empty (204) nor NOA's table, so a portal page is never read as "no quakes".
bool formatQuakes(const char *body, double lat, double lon, uint32_t nowUtc, const QuakeQuery &q, const char *placeName,
                  char *out, size_t outLen);

// Open-Meteo geocoder URL for a place name, percent-encoding its UTF-8 bytes.
bool geocodeUrl(char *out, size_t outLen, const char *place);

// The first result's coordinates and name. False when there is none.
bool parseGeocode(const char *json, double &lat, double &lon, char *name, size_t nameLen);

} // namespace meshbotweb
#endif
