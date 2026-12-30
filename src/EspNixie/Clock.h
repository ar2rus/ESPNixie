#pragma once
#include <stdint.h>
enum class Request : uint32_t { Idle = 0, Narodmon = 0x4e580101, Ugms = 0x4e580102 };
void markRequest(Request request);
void clockSetup();
void clockLoop();
