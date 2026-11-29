#pragma once
// Real responses captured on 2026-11-28 for MeshBot's weather and quake commands, shared by
// test_meshbot_web (the parsers) and test_meshbot (the command flow): Open-Meteo for 37.98,23.73,
// its geocoder for "thessaloniki", and NOA's FDSN text feed around Athens.
#include <cstdint>

static const char kForecastJson[] =
    R"({"latitude":37.960266,"longitude":23.727842,"generationtime_ms":0.39887428283691406,"utc_offset_seconds":7200,"timezone":"Europe/Athens","timezone_abbreviation":"GMT+2","elevation":99.0,"current_units":{"time":"iso8601","interval":"seconds","temperature_2m":"°C","weather_code":"wmo code","wind_speed_10m":"km/h","wind_direction_10m":"°"},"current":{"time":"2026-11-28T23:30","interval":900,"temperature_2m":15.7,"weather_code":3,"wind_speed_10m":8.9,"wind_direction_10m":140},"daily_units":{"time":"iso8601","weather_code":"wmo code","temperature_2m_max":"°C","temperature_2m_min":"°C","precipitation_probability_max":"%","precipitation_sum":"mm","wind_speed_10m_max":"km/h","wind_direction_10m_dominant":"°"},"daily":{"time":["2026-11-28","2026-11-29","2026-11-30","2026-12-01","2026-12-02","2026-12-03","2026-12-04"],"weather_code":[95,80,3,61,3,3,0],"temperature_2m_max":[18.0,15.7,10.2,8.9,9.2,10.4,13.4],"temperature_2m_min":[14.2,9.4,7.3,3.6,2.5,3.1,3.0],"precipitation_probability_max":[80,100,45,3,9,5,0],"precipitation_sum":[6.30,68.80,0.00,0.20,0.00,0.00,0.00],"wind_speed_10m_max":[13.0,36.6,32.5,20.5,16.7,14.1,10.8],"wind_direction_10m_dominant":[148,40,29,14,8,346,3]}})";

static const char kGeocodeJson[] =
    R"({"results":[{"id":734077,"name":"Thessaloniki","latitude":40.64072,"longitude":22.93493,"elevation":-9999.0,"feature_code":"PPLA","country_code":"GR","admin1_id":6697801,"admin2_id":734075,"admin3_id":8133841,"timezone":"Europe/Athens","population":317778,"country_id":390903,"country":"Greece","admin1":"Central Macedonia","admin2":"Thessaloniki","admin3":"Thessaloniki"}],"generationtime_ms":0.07736683})";

// NOA's FDSN text feed, as queried on 2026-11-28 around Athens. Time is UTC.
#define NOA_HEADER                                                                                                               \
    "#EventID|Time|Latitude|Longitude|Depth/km|Author|Catalog|Contributor|ContributorID|MagType|Magnitude|MagAuthor|"            \
    "EventLocationName|EventType\n"
#define NOA_ROW1                                                                                                                 \
    "noa2026xgbaa|2026-11-27T12:56:49.143563|38.161469|22.012482|51.33184814|K.Fragouli||NOAIG|noa2026xgbaa|MLh|"                \
    "3.011139926|K.Fragouli|Greece|earthquake\n"
#define NOA_ROW2                                                                                                                 \
    "noa2026wyvhu|2026-11-23T14:08:03.649981|38.709869|23.189850|14.02276611|G.Panopoulou||NOAIG|noa2026wyvhu|MLh|"              \
    "3.440688487|G.Panopoulou|Greece|earthquake\n"
static const char kNoaText[] = NOA_HEADER NOA_ROW1 NOA_ROW2;
static const uint32_t kNowUtc = 1795795009; // 2026-11-27T15:56:49Z, three hours after ROW1
