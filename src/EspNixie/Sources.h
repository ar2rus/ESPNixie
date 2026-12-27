#pragma once
#include "RoomProbe.h"
#include "Ugms.h"
extern Settings config;
extern Reading readings[channels];
extern Weather weather;
extern PressureCache pressure;
extern bool pressureLookup;
extern RoomProbe room;
extern int selected[3];
extern uint32_t lastPoll, pollDuration, pollGap, pollLate, lastGood, pollBytes, invalidMessages,
    badSubscriptions;
extern int httpCode, apiCode, brokerCode;
extern bool polled, brokerConnected, gotWeather;
void sourcesBegin();
uint32_t pollWaitMs(uint32_t now);
void sourcesTick(bool online, bool allowPoll);
void selectWeather(uint32_t now);

void publishChanges();

extern ResponsePreview preview;
extern char responseHeaders[256];
void clearWeather();
void lineStatus(JsonDocument &d);
extern uint32_t headerMs, bodyMs;

extern int weatherSource[3];
extern ugms::Stations stationsUgms;
void ugmsStatus(JsonDocument &d, uint32_t now);
