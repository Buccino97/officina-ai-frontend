#pragma once
#include <Arduino.h>

// Tipi usati anche nei prototipi delle funzioni: devono stare in un header,
// altrimenti l'IDE Arduino genera i prototipi prima della loro definizione.
enum Mood { FELICE, CURIOSO, SORPRESO, ASSONNATO, INNAMORATO, N_MOODS };
enum App { SPARKY, CLOCK, WEATHER, GAME, MONITOR, WIFI, N_APPS };
enum MState { ONLINE, LAN_ONLY, OFFLINE };
enum Net { AP_ONLY, JOINING, NET_ONLINE };
enum Sky { SERENO, NUVOLE, NEBBIA, PIOGGIA, NEVE, TEMPORALE };
enum GameState { READY, PLAYING, OVER };

struct Star { int16_t x, y; float phase, speed; };
struct Heart { float x, y, vy, phase; int size; bool on; };
struct Weather { bool ok; float temp, tmin, tmax; int code, rain; bool day; int32_t offset; };
struct Block { float x; int w, h; };
struct LogEntry { uint32_t when, dur; uint8_t type; };
