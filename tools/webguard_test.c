/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 JSJ Designs LLC
 * cc -Wall -Wextra -fsanitize=address,undefined -I main tools/webguard_test.c -o /tmp/webguard_test */
#include <assert.h>
#include "webguard.h"
int main(void)
{
    const char *ip = "192.0.2.1";
    assert(webguard_allow(ip, ip, NULL, NULL, false, NULL));
    assert(webguard_allow("tangloader.local", ip, NULL, NULL, true, "1"));
    assert(webguard_allow("TANGLOADER.local:80", ip, "http://tangloader.local", "same-origin", true, "1"));
    assert(webguard_allow(ip, ip, "http://192.0.2.1:80", NULL, true, "1"));
    assert(!webguard_allow(ip, ip, NULL, NULL, true, NULL));
    assert(!webguard_allow(ip, ip, NULL, NULL, true, "0"));
    assert(!webguard_allow(ip, ip, NULL, NULL, true, "1x"));
    assert(!webguard_allow(ip, ip, "http://evil.example", NULL, true, "1"));
    assert(!webguard_allow(ip, ip, "null", NULL, true, "1"));
    assert(!webguard_allow(ip, ip, NULL, "cross-site", false, NULL));
    assert(!webguard_allow("evil.example", ip, "http://evil.example", "same-origin", true, "1"));
    assert(!webguard_host("tangloader.local.evil.example", ip));
    assert(!webguard_host("tangloader.local:8080", ip));
    assert(!webguard_host("192.0.2.2", ip));
    assert(!webguard_host("", ip));
    assert(!webguard_host(NULL, ip));
    assert(!webguard_origin("http://tangloader.local/", "tangloader.local"));
    assert(!webguard_origin("http://tangloader.local@evil.example", "tangloader.local"));
    assert(!webguard_origin("https://tangloader.local", "tangloader.local"));
    assert(!webguard_origin("http://tangloader.local:8080", "tangloader.local"));
    puts("20 browser-boundary checks passed");
}
