#pragma once
#include <stdbool.h>
#include <string.h>

/* Leave space for the terminator in the DHCP hostname. */
#define TL_HOST_LEN 32
static inline bool tl_hostname_valid(const char *name)
{
    size_t n = strlen(name);
    if (!n || n >= TL_HOST_LEN || name[0] == '-' || name[n - 1] == '-') return false;
    bool letter = false;
    for (size_t i = 0; i < n; ++i) {
        char c = name[i];
        if (c >= 'a' && c <= 'z') letter = true;
        else if (c != '-' && !(c >= '0' && c <= '9')) return false;
    }
    return letter;
}
