/****************************************************************************
 * pnut-os/src/mesh/mesh_answers.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MESH_MESH_ANSWERS_H
#define __PNUT_OS_MESH_MESH_ANSWERS_H

/* What a provider that is attached says and asks, and what the mesh layer
 * makes of it (RFC 0039): those of mesh_link_ops_s, which says when each is
 * called and what is checked before, but for who comes and goes (mesh.c).
 * arg is the layer, struct mesh_s.
 *
 * What a provider says is a stranger's word.  A number that no radio
 * measures is taken as not said.  The owner's node written short, which goes
 * onto the topic, has to be a piece of its id, or it could be a name.  A key
 * is taken for an order alone, an identity for one to make it: no provider
 * replaces the owner's by itself.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <pnut/compiler.h>
#include <pnut/service.h>

#include "pnut/mesh_provider.pnut.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The shortest identity, in bytes.  A shorter one is no mesh's: its provider
 * is mistaken, and the one there would be lost for it.
 */

#define MESH_IDENTITY_MIN  32

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The owner's node, and the times it was told and texts were sent */

pnut_mesh_provider_error_code_t
mesh_answers_own_node(FAR void *arg, FAR const char *id,
                      FAR const pnut_mesh_provider_own_node_request_t *in);

/* What the layer keeps, or the owner gave for a channel */

pnut_mesh_provider_error_code_t
mesh_answers_known_channels(FAR void *arg, FAR const char *id,
                            FAR const pnut_mesh_provider_known_request_t *in,
                            FAR pnut_mesh_provider_known_channels_t *out);
void
mesh_answers_known_nodes(FAR void *arg, FAR const char *id,
                         FAR const pnut_mesh_provider_known_request_t *in,
                         FAR pnut_mesh_provider_known_nodes_t *out);

/* What it heard, and what became of an order */

pnut_mesh_provider_error_code_t
mesh_answers_heard(FAR void *arg, FAR const char *id,
                   FAR const pnut_mesh_provider_heard_request_t *in);
pnut_mesh_provider_error_code_t
mesh_answers_received(FAR void *arg, FAR const char *id,
                      FAR const pnut_mesh_provider_received_request_t *in);
void mesh_answers_report(FAR void *arg, FAR const char *id,
                         FAR const pnut_mesh_provider_report_request_t *in);

/* What it wants on the flash: answered once it is there */

void mesh_answers_keys(FAR void *arg, FAR const char *id,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_mesh_provider_keys_request_t *in);
void
mesh_answers_channels(FAR void *arg, FAR const char *id,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_mesh_provider_channels_request_t *in);

#endif /* __PNUT_OS_MESH_MESH_ANSWERS_H */
