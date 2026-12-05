#include <stdbool.h>
#include "netease.h"

#pragma once

bool download_start(const ne_track_t *track, int quality);
bool download_busy(void);
int download_progress(void);
const char *download_status(void);
