#include <stdbool.h>
#include "netease.h"

#pragma once

bool download_start(const ne_track_t *track, int quality);
bool download_busy(void);
int download_progress(void);
void download_status(char *out, size_t out_len);
