#pragma once
// Included before everything else in Lua's io library, whose file names then are UTF-8 like all text in scripts.
#include <stdio.h>
FILE* lens_open_file(const char* name, const char* mode);
#define fopen lens_open_file
