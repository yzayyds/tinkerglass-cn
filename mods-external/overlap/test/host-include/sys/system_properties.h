/* Host stand-in for bionic's <sys/system_properties.h>: no properties, so pane.c refuses GFX1 on the PC.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef HOST_SYSTEM_PROPERTIES_H
#define HOST_SYSTEM_PROPERTIES_H
#define PROP_VALUE_MAX 92
static inline int __system_property_get(const char *name, char *value) { (void)name; value[0] = 0; return 0; }
static inline int __system_property_set(const char *name, const char *value) { (void)name; (void)value; return -1; }
#endif
