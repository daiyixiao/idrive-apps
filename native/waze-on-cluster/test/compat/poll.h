/* Host compile-check shim: MSVC has no <poll.h>. Only map_feeds.h needs
 * the pollfd type and two flags; /c builds do not link, so poll() itself
 * is not declared. */
#pragma once
struct pollfd { int fd; short events; short revents; };
#define POLLIN 0x001
#define POLLOUT 0x004
