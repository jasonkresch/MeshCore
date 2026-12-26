// The mocks of the unit tests, plus what the message layer needs
#pragma once
#include "../../mocks/Arduino.h"
#include <stdio.h>
inline char* ltoa(long v, char* s, int) { sprintf(s, "%ld", v); return s; }
