// Unit tests for src/modules/MeshBotWeb.cpp - the pure parse/format/URL helpers behind MeshBot's weather
// and quake commands. Deliberately does NOT include TestUtil.h: no NodeDB, no router, no network.
//
// The fixtures are real responses captured on 2026-11-28 (Open-Meteo for 37.98,23.73, its geocoder
// for "thessaloniki", NOA's FDSN text feed), so a parser that only works on hand-written JSON fails
// here. Every formatted reply must fit MeshBot's 200-byte reply buffer: a longer one is truncated
// mid-emoji on the air.
#include "configuration.h"
#include <cstring>
#include <string>
#include <unity.h>

#if !MESHTASTIC_EXCLUDE_MESHBOT
#include "modules/MeshBotWeb.h"
#include "support/meshbot_web_fixtures.h"

using namespace meshbotweb;

static Forecast parsedFixture()
{
    Forecast f;
    TEST_ASSERT_TRUE(parseForecast(kForecastJson, f));
    return f;
}

static void test_parseForecast_fixture()
{
    Forecast f = parsedFixture();
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 15.7f, f.nowTemp);
    TEST_ASSERT_EQUAL_INT(3, f.nowCode);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 8.9f, f.nowWind);
    TEST_ASSERT_EQUAL_INT(140, f.nowDir);
    TEST_ASSERT_EQUAL_UINT8(7, f.days);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 15.7f, f.day[1].tmax);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 68.8f, f.day[1].rain);
    TEST_ASSERT_EQUAL_INT(0, f.day[6].code);
    TEST_ASSERT_EQUAL_STRING("2026-11-28", f.day[0].date);
}

static void test_parseForecast_rejectsError()
{
    Forecast f;
    TEST_ASSERT_FALSE(parseForecast(R"({"error":true,"reason":"x"})", f));
    // A body cut at the fetch buffer's end loses the daily block.
    char half[sizeof(kForecastJson) / 2 + 1];
    memcpy(half, kForecastJson, sizeof(half) - 1);
    half[sizeof(half) - 1] = '\0';
    TEST_ASSERT_FALSE(parseForecast(half, f));
    TEST_ASSERT_FALSE(parseForecast("", f));
}

static void expectView(WeatherView view, const char *place, const char *expected)
{
    char out[200];
    formatWeather(parsedFixture(), view, place, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING(expected, out);
    TEST_ASSERT_TRUE(strlen(out) < sizeof(out) - 1);
}

static void test_formatWeather_today()
{
    expectView(WeatherView::Today, nullptr, "Now 16° ☁️ 9km/h SE · Today 14/18° ⛈️ 80%");
}

static void test_formatWeather_tomorrow()
{
    expectView(WeatherView::Tomorrow, nullptr, "Tmrw 9/16° 🌦️ 100% 68.8mm · wind 37km/h NE");
}

static void test_formatWeather_week()
{
    expectView(WeatherView::Week, nullptr, "Sa ⛈️14/18 Su 🌦️9/16 Mo ☁️7/10 Tu 🌧️4/9 We ☁️3/9 Th ☁️3/10 Fr ☀️3/13");
}

static void test_formatWeather_placePrefix()
{
    expectView(WeatherView::Today, "Thessaloniki", "Thessaloniki: Now 16° ☁️ 9km/h SE · Today 14/18° ⛈️ 80%");
}

// A slash between min and max, so a frost day reads "-6/-1°", not "-6--1°".
static void test_formatWeather_negativeRange()
{
    Forecast f = parsedFixture();
    f.day[0].tmin = -6.2f;
    f.day[0].tmax = -1.4f;
    f.nowTemp = -5.0f;
    char out[200];
    formatWeather(f, WeatherView::Today, nullptr, out, sizeof(out));
    TEST_ASSERT_NOT_NULL(strstr(out, "Now -5° "));
    TEST_ASSERT_NOT_NULL(strstr(out, "Today -6/-1° "));
    formatWeather(f, WeatherView::Week, nullptr, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING_LEN("Sa ⛈️-6/-1 ", out, strlen("Sa ⛈️-6/-1 "));
}

static void test_wmoEmoji_table()
{
    TEST_ASSERT_EQUAL_STRING("☀️", wmoEmoji(0));
    TEST_ASSERT_EQUAL_STRING("🌤️", wmoEmoji(2));
    TEST_ASSERT_EQUAL_STRING("☁️", wmoEmoji(3));
    TEST_ASSERT_EQUAL_STRING("🌫️", wmoEmoji(45));
    TEST_ASSERT_EQUAL_STRING("🌦️", wmoEmoji(53));
    TEST_ASSERT_EQUAL_STRING("🌧️", wmoEmoji(63));
    TEST_ASSERT_EQUAL_STRING("🌨️", wmoEmoji(75));
    TEST_ASSERT_EQUAL_STRING("🌦️", wmoEmoji(81));
    TEST_ASSERT_EQUAL_STRING("🌨️", wmoEmoji(86));
    TEST_ASSERT_EQUAL_STRING("⛈️", wmoEmoji(95));
    TEST_ASSERT_EQUAL_STRING("⛈️", wmoEmoji(99));
    TEST_ASSERT_EQUAL_STRING("?", wmoEmoji(42));
}

static void test_parseWeatherArgs()
{
    WeatherView v;
    const char *place;
    parseWeatherArgs("", v, place);
    TEST_ASSERT_TRUE(v == WeatherView::Today);
    TEST_ASSERT_NULL(place);
    parseWeatherArgs("tmrw", v, place);
    TEST_ASSERT_TRUE(v == WeatherView::Tomorrow);
    TEST_ASSERT_NULL(place);
    parseWeatherArgs("week athens", v, place);
    TEST_ASSERT_TRUE(v == WeatherView::Week);
    TEST_ASSERT_EQUAL_STRING("athens", place);
    parseWeatherArgs("Athens", v, place);
    TEST_ASSERT_TRUE(v == WeatherView::Today);
    TEST_ASSERT_EQUAL_STRING("Athens", place);
    parseWeatherArgs("TMRW", v, place);
    TEST_ASSERT_TRUE(v == WeatherView::Tomorrow);
    TEST_ASSERT_NULL(place);
    // A view word that is only a prefix of the place is still the place.
    parseWeatherArgs("weekend", v, place);
    TEST_ASSERT_TRUE(v == WeatherView::Today);
    TEST_ASSERT_EQUAL_STRING("weekend", place);
}

static void test_weatherUrl()
{
    char url[512];
    TEST_ASSERT_TRUE(weatherUrl(url, sizeof(url), 37.98, 23.73));
    // Plain HTTP on purpose: a TLS session costs ~40 KB of a T-Beam's heap, and with no certificate
    // check it bought nothing. Open-Meteo serves HTTP; NOA does not, so quake stays on HTTPS.
    TEST_ASSERT_EQUAL_STRING_LEN("http://api.open-meteo.com/v1/forecast?", url, 38);
    TEST_ASSERT_NOT_NULL(strstr(url, "latitude=37.9800&longitude=23.7300"));
    TEST_ASSERT_NOT_NULL(strstr(url, "forecast_days=7"));
    TEST_ASSERT_NOT_NULL(strstr(url, "timezone=auto"));
    char tiny[40];
    TEST_ASSERT_FALSE(weatherUrl(tiny, sizeof(tiny), 37.98, 23.73));
}

static void test_formatQuakes_fixture()
{
    char out[200];
    formatQuakes(kNoaText, 37.98, 23.73, kNowUtc, QuakeQuery{}, nullptr, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("M3.0 152km W · 3h ago · 51km\nM3.4 94km NNW · 4d ago · 14km", out);
}

static void test_formatQuakes_none()
{
    char out[200];
    formatQuakes(NOA_HEADER, 37.98, 23.73, kNowUtc, QuakeQuery{}, nullptr, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("No M3+ quakes within 150km in 48h.", out);
    formatQuakes(NOA_HEADER, 37.98, 23.73, kNowUtc, QuakeQuery{7, 2.0f}, nullptr, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("No M2+ quakes within 150km in 7d.", out);
    formatQuakes(NOA_HEADER, 37.98, 23.73, kNowUtc, QuakeQuery{1, 2.5f}, nullptr, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("No M2.5+ quakes within 150km in 24h.", out);
    // An empty body (NOA answers 204 No Content for no events) is the same as no rows.
    formatQuakes("", 37.98, 23.73, kNowUtc, QuakeQuery{}, nullptr, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("No M3+ quakes within 150km in 48h.", out);
}

static void test_formatQuakes_truncatedRow()
{
    // The fetch buffer can end mid-row; a partial row must not become a bogus quake.
    char body[sizeof(kNoaText)];
    snprintf(body, sizeof(body), "%s%.60s", NOA_HEADER NOA_ROW1, NOA_ROW2);
    char out[200];
    formatQuakes(body, 37.98, 23.73, kNowUtc, QuakeQuery{}, nullptr, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("M3.0 152km W · 3h ago · 51km", out);
}

static void test_formatQuakes_fitsBuffer()
{
    std::string body = NOA_HEADER;
    for (int i = 0; i < 10; i++)
        body += NOA_ROW1;
    char out[200];
    formatQuakes(body.c_str(), 37.98, 23.73, kNowUtc, QuakeQuery{}, nullptr, out, sizeof(out));
    TEST_ASSERT_TRUE(strlen(out) < sizeof(out) - 1);
    // Whole lines only: the reply ends exactly where a line does.
    const char *line = "M3.0 152km W · 3h ago · 51km";
    TEST_ASSERT_EQUAL_STRING(line, out + strlen(out) - strlen(line));
}

// With TLS unchecked, a captive portal or a link cut mid-body can hand back a 200 that isn't NOA's
// table. Reading that as "no quakes" would be a false all-clear, so only NOA's header or an empty
// (204) body counts as an answer.
static void test_formatQuakes_rejectsGarbage()
{
    char out[200];
    TEST_ASSERT_FALSE(formatQuakes("<html><body>Login to the hotspot</body></html>", 37.98, 23.73, kNowUtc, QuakeQuery{}, nullptr,
                                   out, sizeof(out)));
    TEST_ASSERT_FALSE(formatQuakes("#EventID|Ti", 37.98, 23.73, kNowUtc, QuakeQuery{}, nullptr, out, sizeof(out)));
    TEST_ASSERT_TRUE(formatQuakes("", 37.98, 23.73, kNowUtc, QuakeQuery{}, nullptr, out, sizeof(out)));
    TEST_ASSERT_TRUE(formatQuakes(NOA_HEADER, 37.98, 23.73, kNowUtc, QuakeQuery{}, nullptr, out, sizeof(out)));
    TEST_ASSERT_TRUE(formatQuakes(kNoaText, 37.98, 23.73, kNowUtc, QuakeQuery{}, nullptr, out, sizeof(out)));
}

static void test_formatQuakes_placePrefix()
{
    char out[200];
    formatQuakes(kNoaText, 37.98, 23.73, kNowUtc, QuakeQuery{}, "Patra", out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING_LEN("Patra: M3.0", out, 11);
}

static void test_parseQuakeArgs()
{
    QuakeQuery q;
    const char *place;
    TEST_ASSERT_TRUE(parseQuakeArgs("", q, place));
    TEST_ASSERT_EQUAL_UINT8(2, q.days);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 3.0f, q.minMag);
    TEST_ASSERT_NULL(place);
    TEST_ASSERT_TRUE(parseQuakeArgs("7d", q, place));
    TEST_ASSERT_EQUAL_UINT8(7, q.days);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 3.0f, q.minMag);
    TEST_ASSERT_NULL(place);
    TEST_ASSERT_TRUE(parseQuakeArgs("m2 7d patra", q, place));
    TEST_ASSERT_EQUAL_UINT8(7, q.days);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 2.0f, q.minMag);
    TEST_ASSERT_EQUAL_STRING("patra", place);
    TEST_ASSERT_TRUE(parseQuakeArgs("M2.5", q, place));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 2.5f, q.minMag);
    TEST_ASSERT_FALSE(parseQuakeArgs("9d", q, place));
    TEST_ASSERT_FALSE(parseQuakeArgs("0d", q, place));
    TEST_ASSERT_FALSE(parseQuakeArgs("M10", q, place));
    // A place that merely starts with M is a place, not a bad magnitude.
    TEST_ASSERT_TRUE(parseQuakeArgs("mykonos", q, place));
    TEST_ASSERT_EQUAL_STRING("mykonos", place);
}

static void test_quakeUrl()
{
    char url[400];
    TEST_ASSERT_TRUE(quakeUrl(url, sizeof(url), 37.98, 23.73, QuakeQuery{}, kNowUtc));
    TEST_ASSERT_NOT_NULL(strstr(url, "https://eida.gein.noa.gr/fdsnws/event/1/query?format=text"));
    TEST_ASSERT_NOT_NULL(strstr(url, "starttime=2026-11-25T15:56:49"));
    TEST_ASSERT_NOT_NULL(strstr(url, "latitude=37.9800&longitude=23.7300"));
    TEST_ASSERT_NOT_NULL(strstr(url, "minmagnitude=3.0"));
    TEST_ASSERT_NOT_NULL(strstr(url, "maxradius=1.35"));
    TEST_ASSERT_NOT_NULL(strstr(url, "orderby=time"));
}

static void test_geocodeUrl_encodesUtf8()
{
    char url[256];
    TEST_ASSERT_TRUE(geocodeUrl(url, sizeof(url), "Αθήνα"));
    TEST_ASSERT_NOT_NULL(strstr(url, "http://geocoding-api.open-meteo.com/v1/search?name=%CE%91%CE%B8%CE%AE%CE%BD%CE%B1&"));
    // The geocoder only matches Greek script when asked in Greek (checked live 2026-11-29: without
    // language=el, "Αθήνα" finds nothing). Latin names stay in the default language.
    TEST_ASSERT_NOT_NULL(strstr(url, "&language=el"));
    TEST_ASSERT_TRUE(geocodeUrl(url, sizeof(url), "thessaloniki"));
    TEST_ASSERT_NULL(strstr(url, "language="));
    TEST_ASSERT_TRUE(geocodeUrl(url, sizeof(url), "new york "));
    TEST_ASSERT_NOT_NULL(strstr(url, "name=new%20york&"));
    TEST_ASSERT_TRUE(geocodeUrl(url, sizeof(url), "A-z0._~"));
    TEST_ASSERT_NOT_NULL(strstr(url, "name=A-z0._~&"));
    TEST_ASSERT_TRUE(geocodeUrl(url, sizeof(url), "a&b"));
    TEST_ASSERT_NOT_NULL(strstr(url, "name=a%26b&"));
}

static void test_parseGeocode()
{
    double lat = 0, lon = 0;
    char name[32];
    TEST_ASSERT_TRUE(parseGeocode(kGeocodeJson, lat, lon, name, sizeof(name)));
    TEST_ASSERT_DOUBLE_WITHIN(1e-5, 40.64072, lat);
    TEST_ASSERT_DOUBLE_WITHIN(1e-5, 22.93493, lon);
    TEST_ASSERT_EQUAL_STRING("Thessaloniki", name);
    TEST_ASSERT_FALSE(parseGeocode(R"({"generationtime_ms":0.1})", lat, lon, name, sizeof(name)));
}

#endif

void setUp(void) {}
void tearDown(void) {}

void setup()
{
    UNITY_BEGIN();
#if !MESHTASTIC_EXCLUDE_MESHBOT
    RUN_TEST(test_parseForecast_fixture);
    RUN_TEST(test_parseForecast_rejectsError);
    RUN_TEST(test_formatWeather_today);
    RUN_TEST(test_formatWeather_tomorrow);
    RUN_TEST(test_formatWeather_week);
    RUN_TEST(test_formatWeather_placePrefix);
    RUN_TEST(test_formatWeather_negativeRange);
    RUN_TEST(test_wmoEmoji_table);
    RUN_TEST(test_parseWeatherArgs);
    RUN_TEST(test_weatherUrl);
    RUN_TEST(test_formatQuakes_fixture);
    RUN_TEST(test_formatQuakes_none);
    RUN_TEST(test_formatQuakes_truncatedRow);
    RUN_TEST(test_formatQuakes_fitsBuffer);
    RUN_TEST(test_formatQuakes_rejectsGarbage);
    RUN_TEST(test_formatQuakes_placePrefix);
    RUN_TEST(test_parseQuakeArgs);
    RUN_TEST(test_quakeUrl);
    RUN_TEST(test_geocodeUrl_encodesUtf8);
    RUN_TEST(test_parseGeocode);
#endif
    exit(UNITY_END());
}

void loop() {}
