#include "MeshBotWeb.h"
#if !MESHTASTIC_EXCLUDE_MESHBOT
#include "gps/GeoCoord.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <strings.h>

namespace meshbotweb
{
namespace
{

void appendf(char *out, size_t outLen, size_t &pos, const char *fmt, ...)
{
    if (pos >= outLen)
        return;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(out + pos, outLen - pos, fmt, ap);
    va_end(ap);
    if (n > 0)
        pos = std::min(pos + (size_t)n, outLen - 1);
}

// Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant's days_from_civil).
long daysFromCivil(int y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long)doe - 719468;
}

// Two-letter English weekday for "YYYY-MM-DD".
const char *weekday(const char *date)
{
    static const char *const names[] = {"Th", "Fr", "Sa", "Su", "Mo", "Tu", "We"}; // 1970-01-01 was a Thursday
    int y = 0;
    unsigned m = 0, d = 0;
    if (sscanf(date, "%d-%u-%u", &y, &m, &d) != 3)
        return "??";
    const long days = daysFromCivil(y, m, d);
    return names[((days % 7) + 7) % 7];
}

// The body of the JSON object `"name":{...}`, as [begin, end). Open-Meteo's objects hold no nested
// objects, so the first '}' closes it.
bool object(const char *json, const char *name, const char *&begin, const char *&end)
{
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\":{", name);
    begin = strstr(json, pat);
    if (!begin)
        return false;
    begin += strlen(pat);
    end = strchr(begin, '}');
    return end != nullptr;
}

// Where the value of "key" starts inside [begin, end), or nullptr.
const char *value(const char *begin, const char *end, const char *key)
{
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(begin, pat);
    return p && p < end ? p + strlen(pat) : nullptr;
}

bool number(const char *begin, const char *end, const char *key, float &v)
{
    const char *p = value(begin, end, key);
    char *stop;
    if (!p)
        return false;
    v = strtof(p, &stop);
    return stop != p;
}

// Up to max numbers from `"key":[a,b,...]`; how many were read, 0 if the key is missing.
int numbers(const char *begin, const char *end, const char *key, float *v, int max)
{
    const char *p = value(begin, end, key);
    if (!p || *p != '[')
        return 0;
    p++;
    int n = 0;
    while (n < max && p < end && *p != ']') {
        char *stop;
        v[n] = strtof(p, &stop);
        if (stop == p)
            return 0;
        n++;
        p = stop;
        if (*p == ',')
            p++;
    }
    return n;
}

const char *compass(int degrees)
{
    return GeoCoord::degreesToBearing((unsigned)(((degrees % 360) + 360) % 360));
}

} // namespace

void parseWeatherArgs(const char *args, WeatherView &view, const char *&place)
{
    view = WeatherView::Today;
    place = nullptr;
    if (!args)
        return;
    while (*args == ' ')
        args++;
    size_t len = strcspn(args, " ");
    if (len == 4 && strncasecmp(args, "tmrw", 4) == 0)
        view = WeatherView::Tomorrow;
    else if (len == 4 && strncasecmp(args, "week", 4) == 0)
        view = WeatherView::Week;
    else
        len = 0;
    args += len;
    while (*args == ' ')
        args++;
    if (*args)
        place = args;
}

bool weatherUrl(char *out, size_t outLen, double lat, double lon)
{
    const int n = snprintf(out, outLen,
                           "http://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
                           "&current=temperature_2m,weather_code,wind_speed_10m,wind_direction_10m"
                           "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max,"
                           "precipitation_sum,wind_speed_10m_max,wind_direction_10m_dominant&timezone=auto&forecast_days=7",
                           lat, lon);
    return n > 0 && (size_t)n < outLen;
}

bool parseForecast(const char *json, Forecast &f)
{
    f = Forecast{};
    const char *cb, *ce, *db, *de;
    if (!json || !object(json, "current", cb, ce) || !object(json, "daily", db, de))
        return false;
    float code, dir;
    if (!number(cb, ce, "temperature_2m", f.nowTemp) || !number(cb, ce, "weather_code", code) ||
        !number(cb, ce, "wind_speed_10m", f.nowWind) || !number(cb, ce, "wind_direction_10m", dir))
        return false;
    f.nowCode = (int)code;
    f.nowDir = (int)dir;

    float codes[7], tmax[7], tmin[7], pop[7], rain[7], wind[7], wdir[7];
    const int n = numbers(db, de, "weather_code", codes, 7);
    if (n < 2 || numbers(db, de, "temperature_2m_max", tmax, 7) != n || numbers(db, de, "temperature_2m_min", tmin, 7) != n ||
        numbers(db, de, "precipitation_probability_max", pop, 7) != n || numbers(db, de, "precipitation_sum", rain, 7) != n ||
        numbers(db, de, "wind_speed_10m_max", wind, 7) != n || numbers(db, de, "wind_direction_10m_dominant", wdir, 7) != n)
        return false;
    const char *t = value(db, de, "time");
    if (!t || *t != '[')
        return false;
    for (int i = 0; i < n; i++) {
        t = strchr(t, '"');
        if (!t || t + 12 > de || t[11] != '"')
            return false;
        WeatherDay &d = f.day[i];
        memcpy(d.date, t + 1, 10);
        d.date[10] = '\0';
        t += 12;
        d.code = (int)codes[i];
        d.tmax = tmax[i];
        d.tmin = tmin[i];
        d.pop = (int)pop[i];
        d.rain = rain[i];
        d.windMax = wind[i];
        d.windDir = (int)wdir[i];
    }
    f.days = (uint8_t)n;
    return true;
}

void formatWeather(const Forecast &f, WeatherView view, const char *placeName, char *out, size_t outLen)
{
    size_t pos = 0;
    out[0] = '\0';
    if (placeName)
        appendf(out, outLen, pos, "%s: ", placeName);
    if (view == WeatherView::Today) {
        const WeatherDay &d = f.day[0];
        appendf(out, outLen, pos, "Now %ld° %s %ldkm/h %s · Today %ld/%ld° %s %d%%", lroundf(f.nowTemp), wmoEmoji(f.nowCode),
                lroundf(f.nowWind), compass(f.nowDir), lroundf(d.tmin), lroundf(d.tmax), wmoEmoji(d.code), d.pop);
    } else if (view == WeatherView::Tomorrow) {
        const WeatherDay &d = f.day[1];
        appendf(out, outLen, pos, "Tmrw %ld/%ld° %s %d%% %.1fmm · wind %ldkm/h %s", lroundf(d.tmin), lroundf(d.tmax),
                wmoEmoji(d.code), d.pop, d.rain, lroundf(d.windMax), compass(d.windDir));
    } else {
        for (int i = 0; i < f.days; i++) {
            const WeatherDay &d = f.day[i];
            appendf(out, outLen, pos, "%s%s %s%ld/%ld", i ? " " : "", weekday(d.date), wmoEmoji(d.code), lroundf(d.tmin),
                    lroundf(d.tmax));
        }
    }
}

const char *wmoEmoji(int code)
{
    if (code == 0)
        return "☀️";
    if (code == 1 || code == 2)
        return "🌤️";
    if (code == 3)
        return "☁️";
    if (code == 45 || code == 48)
        return "🌫️";
    if ((code >= 51 && code <= 57) || (code >= 80 && code <= 82))
        return "🌦️";
    if (code >= 61 && code <= 67)
        return "🌧️";
    if ((code >= 71 && code <= 77) || code == 85 || code == 86)
        return "🌨️";
    if (code >= 95 && code <= 99)
        return "⛈️";
    return "?";
}

bool parseQuakeArgs(const char *args, QuakeQuery &q, const char *&place)
{
    q = QuakeQuery{};
    place = nullptr;
    if (!args)
        return true;
    for (;;) {
        while (*args == ' ')
            args++;
        const size_t len = strcspn(args, " ");
        if (len == 0)
            return true;
        if (len >= 2 && strspn(args, "0123456789") == len - 1 && tolower(args[len - 1]) == 'd') {
            const int days = atoi(args);
            if (days < 1 || days > 7)
                return false;
            q.days = (uint8_t)days;
        } else if (len >= 2 && tolower(args[0]) == 'm' && strspn(args + 1, "0123456789.") == len - 1) {
            const float mag = strtof(args + 1, nullptr);
            if (mag < 0 || mag > 9)
                return false;
            q.minMag = mag;
        } else {
            place = args;
            return true;
        }
        args += len;
    }
}

bool quakeUrl(char *out, size_t outLen, double lat, double lon, const QuakeQuery &q, uint32_t nowUtc)
{
    const time_t start = (time_t)nowUtc - (time_t)q.days * 86400;
    struct tm t;
    gmtime_r(&start, &t);
    const int n = snprintf(out, outLen,
                           "https://eida.gein.noa.gr/fdsnws/event/1/query?format=text&starttime=%04d-%02d-%02dT%02d:%02d:%02d"
                           "&latitude=%.4f&longitude=%.4f&maxradius=1.35&minmagnitude=%.1f&orderby=time&limit=10",
                           t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, lat, lon, q.minMag);
    return n > 0 && (size_t)n < outLen;
}

bool formatQuakes(const char *body, double lat, double lon, uint32_t nowUtc, const QuakeQuery &q, const char *placeName,
                  char *out, size_t outLen)
{
    size_t pos = 0;
    out[0] = '\0';
    static const char header[] = "#EventID|Time|";
    if (body && *body && strncmp(body, header, sizeof(header) - 1) != 0)
        return false;
    if (placeName)
        appendf(out, outLen, pos, "%s: ", placeName);
    const size_t start = pos;
    for (const char *p = body ? body : ""; *p;) {
        const size_t lineLen = strcspn(p, "\n");
        char row[256];
        snprintf(row, sizeof(row), "%.*s", (int)lineLen, p);
        p += lineLen + (p[lineLen] == '\n');
        if (row[0] == '#')
            continue;
        // All 14 columns, so a row the fetch buffer cut short is never read as a quake.
        const char *f[14];
        int n = 0;
        for (char *s = row; n < 14; n++) {
            f[n] = s;
            s = strchr(s, '|');
            if (!s)
                break;
            *s++ = '\0';
        }
        int y;
        unsigned mo, d, h, mi, sec;
        if (n < 13 || sscanf(f[1], "%d-%u-%uT%u:%u:%u", &y, &mo, &d, &h, &mi, &sec) != 6)
            continue;
        const double qlat = atof(f[2]), qlon = atof(f[3]);
        const uint32_t when = (uint32_t)(daysFromCivil(y, mo, d) * 86400 + h * 3600 + mi * 60 + sec);
        const uint32_t ago = nowUtc > when ? nowUtc - when : 0;
        char agoText[12];
        if (ago < 3600)
            snprintf(agoText, sizeof(agoText), "%um", (unsigned)(ago / 60));
        else if (ago < 48 * 3600)
            snprintf(agoText, sizeof(agoText), "%uh", (unsigned)(ago / 3600));
        else
            snprintf(agoText, sizeof(agoText), "%ud", (unsigned)(ago / 86400));
        const int deg = (int)lround(GeoCoord::toDegrees(GeoCoord::bearing(lat, lon, qlat, qlon)));
        char line[64];
        const int len =
            snprintf(line, sizeof(line), "M%.1f %ldkm %s · %s ago · %ldkm", atof(f[10]),
                     lroundf(GeoCoord::latLongToMeter(lat, lon, qlat, qlon) / 1000), compass(deg), agoText, lround(atof(f[4])));
        const size_t sep = pos > start ? 1 : 0;
        if (len <= 0 || pos + sep + (size_t)len >= outLen)
            break;
        appendf(out, outLen, pos, "%s%s", sep ? "\n" : "", line);
    }
    if (pos == start) {
        char window[8];
        if (q.days <= 2)
            snprintf(window, sizeof(window), "%uh", q.days * 24u);
        else
            snprintf(window, sizeof(window), "%ud", (unsigned)q.days);
        appendf(out, outLen, pos, "No M%g+ quakes within 150km in %s.", q.minMag, window);
    }
    return true;
}

bool geocodeUrl(char *out, size_t outLen, const char *place)
{
    size_t pos = 0;
    out[0] = '\0';
    appendf(out, outLen, pos, "http://geocoding-api.open-meteo.com/v1/search?name=");
    size_t len = strlen(place);
    while (len && place[len - 1] == ' ')
        len--;
    bool greek = false;
    for (size_t i = 0; i < len; i++) {
        const unsigned char c = (unsigned char)place[i];
        greek |= c == 0xCE || c == 0xCF; // UTF-8 lead bytes of the Greek block
        if (isalnum(c) || strchr("-._~", c))
            appendf(out, outLen, pos, "%c", c);
        else
            appendf(out, outLen, pos, "%%%02X", c);
    }
    // The geocoder matches Greek script only when asked in Greek.
    appendf(out, outLen, pos, "&count=1&format=json%s", greek ? "&language=el" : "");
    return pos < outLen - 1;
}

bool parseGeocode(const char *json, double &lat, double &lon, char *name, size_t nameLen)
{
    const char *b = json ? strstr(json, "\"results\":[{") : nullptr;
    const char *e = b ? strchr(b, '}') : nullptr;
    if (!e)
        return false;
    const char *la = value(b, e, "latitude"), *lo = value(b, e, "longitude"), *nm = value(b, e, "name");
    if (!la || !lo || !nm || *nm != '"')
        return false;
    lat = atof(la);
    lon = atof(lo);
    nm++;
    snprintf(name, nameLen, "%.*s", (int)strcspn(nm, "\""), nm);
    return true;
}

} // namespace meshbotweb
#endif
