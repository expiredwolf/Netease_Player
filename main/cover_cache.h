#pragma once

const char *cover_cache_fetch(const char *url);
const char *cover_cache_path(void);
void cover_cache_set_file(const char *path);
void cover_cache_clear(void);
