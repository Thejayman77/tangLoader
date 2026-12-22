#pragma once
/* Generic builds never import a legacy identity. A private migration
 * build substitutes a header with the original trusted pins. */
static inline void linux_upgrade_boot(bool ready) { (void)ready; }
