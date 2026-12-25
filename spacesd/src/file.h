// file.h — small state files on disk.
#pragma once
#include <stdbool.h>

// Replaces path with text through path.tmp. On any failure path keeps its contents and errno says why.
bool file_replace(const char* path, const char* text);
