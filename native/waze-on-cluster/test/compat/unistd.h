/* Host compile-check shim: MSVC has no <unistd.h>. map_feed.cpp uses
 * chmod only; /c builds do not link, so a declaration is enough. */
#pragma once
int chmod(const char *path, int mode);
