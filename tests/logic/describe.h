/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef DESCRIBE_H
#define DESCRIBE_H

/*
 * The steps that LogicBridge and LogicBridge2712 share: what the module of brcm_pcie_soc reads from
 * the device tree.
 *
 *     version=<number>   which version of devicetree.resource to serve, 2 without it; before tree=
 *     tree=<file>        the blob to serve. Before every other step
 *     describe=<path>    the node as the module describes it
 */

#include <exec/types.h>

struct brcm_pcie;
struct Library;

BOOL step_version(void *context, const char *prefix, const char *operands);
BOOL step_tree(void *context, const char *prefix, const char *operands);
BOOL step_describe(void *context, const char *prefix, const char *operands);
const struct brcm_pcie *described(void);
struct Library *served_tree(void);
void print_state(const void *context, const char *prefix);

#endif /* DESCRIBE_H */
