/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 JSJ Designs LLC
 * Browser request boundary; not authentication against LAN clients. */
#pragma once
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

static inline bool webguard_host(const char *host, const char *ip, const char *label)
{
    if (!host || !*host) return false;
    char local[40], dotted[40];
    if (!label || strlen(label) > 31) return false;
    snprintf(local, sizeof local, "%s.local", label);
    snprintf(dotted, sizeof dotted, "%s.local.", label);
    const char *names[] = {local, dotted, ip};
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
        if (!names[i] || !*names[i]) continue;
        size_t n = strlen(names[i]);
        if (!strncasecmp(host, names[i], n) && (!host[n] || !strcmp(host + n, ":80"))) return true;
    }
    return false;
}
static inline bool webguard_origin(const char *origin, const char *host)
{
    /* An absent Origin permits CLI clients. An explicit null does not. */
    if (!origin) return true;
    if (strncasecmp(origin, "http://", 7)) return false;
    const char *authority = origin + 7;
    size_t a = strlen(authority), h = strlen(host);
    if (a >= 3 && !strcmp(authority + a - 3, ":80")) a -= 3;
    if (h >= 3 && !strcmp(host + h - 3, ":80")) h -= 3;
    return a == h && !strncasecmp(authority, host, a);
}
static inline bool webguard_allow(const char *host, const char *ip, const char *label, const char *origin,
                                  const char *fetch_site, bool writes, const char *header)
{
    return webguard_host(host, ip, label) && webguard_origin(origin, host) &&
           (!fetch_site || strcmp(fetch_site, "cross-site")) &&
           (!writes || (header && !strcmp(header, "1")));
}
