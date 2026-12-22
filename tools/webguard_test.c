/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 JSJ Designs LLC
 * cc -Wall -Wextra -fsanitize=address,undefined -I main tools/webguard_test.c -o /tmp/webguard_test */
#include <assert.h>
#include "webguard.h"
#include "hostname.h"
int main(void)
{
    const char *ip = "192.0.2.1";
    assert(webguard_allow(ip, ip, "tangloader", NULL, NULL, false, NULL));
    assert(webguard_allow("tangloader.local", ip, "tangloader", NULL, NULL, true, "1"));
    assert(webguard_allow("TANGLOADER.local:80", ip, "tangloader", "http://tangloader.local", "same-origin", true, "1"));
    assert(webguard_allow(ip, ip, "tangloader", "http://192.0.2.1:80", NULL, true, "1"));
    assert(!webguard_allow(ip, ip, "tangloader", NULL, NULL, true, NULL));
    assert(!webguard_allow(ip, ip, "tangloader", NULL, NULL, true, "0"));
    assert(!webguard_allow(ip, ip, "tangloader", NULL, NULL, true, "1x"));
    assert(!webguard_allow(ip, ip, "tangloader", "http://evil.example", NULL, true, "1"));
    assert(!webguard_allow(ip, ip, "tangloader", "null", NULL, true, "1"));
    assert(!webguard_allow(ip, ip, "tangloader", NULL, "cross-site", false, NULL));
    assert(!webguard_allow("evil.example", ip, "tangloader", "http://evil.example", "same-origin", true, "1"));
    assert(!webguard_host("tangloader.local.evil.example", ip, "tangloader"));
    assert(!webguard_host("tangloader.local:8080", ip, "tangloader"));
    assert(!webguard_host("192.0.2.2", ip, "tangloader"));
    assert(!webguard_host("", ip, "tangloader"));
    assert(!webguard_host(NULL, ip, "tangloader"));
    assert(!webguard_origin("http://tangloader.local/", "tangloader.local"));
    assert(!webguard_origin("http://tangloader.local@evil.example", "tangloader.local"));
    assert(!webguard_origin("https://tangloader.local", "tangloader.local"));
    assert(!webguard_origin("http://tangloader.local:8080", "tangloader.local"));
    assert(webguard_host("living-room.local.:80", ip, "living-room"));
    assert(!webguard_host("tangloader.local", ip, "living-room"));
    assert(webguard_host(ip, ip, "living-room"));
    assert(tl_hostname_valid("living-room2"));
    assert(!tl_hostname_valid("invalid.local") && !tl_hostname_valid("123"));
    assert(!tl_hostname_valid("-name") && !tl_hostname_valid("name-"));
    assert(!tl_hostname_valid("") && !tl_hostname_valid("a2345678901234567890123456789012"));
    assert(tl_hostname_valid("a234567890123456789012345678901"));
    puts("PASS browser boundary and hostname checks");
}
