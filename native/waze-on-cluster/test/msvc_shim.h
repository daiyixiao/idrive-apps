/* MSVC forced-include shim for host-side compile checks only.
 * cluster-render's log.h uses GCC's __attribute__, which MSVC cannot parse.
 * Defining it away loses format-string checking but keeps the declarations. */
#ifndef FULLVIEW_MSVC_SHIM_H
#define FULLVIEW_MSVC_SHIM_H
#define __attribute__(x)
#endif
