#pragma once
#include "Data.h"
extern Settings config;
extern Reading readings[channels];
extern Weather weather;
extern int selected[3];
extern uint32_t lastPoll, pollDuration, pollGap, pollLate, lastGood, pollBytes, invalidMessages,
    badSubscriptions;
extern int httpCode, apiCode, brokerCode;
extern bool polled, brokerConnected, probeFound, gotWeather;
void sourcesBegin();
void sourcesTick(bool online);
void selectWeather(uint32_t now);

void publishChanges();
