/****************************************************************************
 * pnut-os/src/mesh/mesh_nets.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The meshes the layer knows, and when their files are read and written
 * (mesh_nets.h).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>

#include "mesh_nets.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NETS_NEVER  UINT64_MAX

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void nets_go(FAR struct mesh_nets_s *nets);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint64_t nets_now(FAR const struct mesh_nets_s *nets)
{
  struct timespec ts;

  if (nets->config.now != NULL)
    {
      return nets->config.now();
    }

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

/* The next wait after a failure, and the one after it */

static uint32_t nets_wait(FAR uint32_t *wait, uint32_t first)
{
  uint32_t ms = *wait == 0 ? first : *wait;

  *wait = ms < MESH_NETS_WAIT_MAX / 2 ? 2 * ms : MESH_NETS_WAIT_MAX;
  return ms;
}

/****************************************************************************
 * Name: nets_about_written, nets_write_about
 *
 * Description:
 *   A mesh's about record on the flash, one write at a time, with the
 *   channels that wait for it in it: they are in use only once it is
 *   written, and what else changed meanwhile goes with the next write.
 *
 ****************************************************************************/

static int nets_write_about(FAR struct mesh_net_s *net);

static void nets_listed(FAR struct mesh_net_s *net, int ret)
{
  FAR pnut_mesh_provider_channels_request_t *list = net->list;

  net->list = NULL;
  if (ret == 0)
    {
      net->listed               = true;
      net->about.channels_count = list->channels_count;
      memcpy(net->about.channels, list->channels, sizeof(list->channels));
    }

  free(list);
  net->list_done(net->list_arg, net, ret);
}

static void nets_saved(FAR struct mesh_net_s *net, int ret)
{
  mesh_nets_done_t done = net->save_done;

  net->save_done = NULL;
  done(net->save_arg, net, ret);
}

static void nets_about_written(FAR void *arg, int ret)
{
  FAR struct mesh_net_s *net = arg;
  FAR struct mesh_nets_s *nets = net->nets;
  bool listing = net->listing;
  bool saving = net->save_done != NULL && !net->save_waits;

  if (!nets->started)
    {
      return;
    }

  net->writing = false;
  if (ret == 0)
    {
      net->wait = 0;
    }
  else if (ret == -ENOTSUP)
    {
      net->newer = true;
      pnut_log(nets->module, PNUT_LOG_WARNING,
               "%s: a newer system wrote what it is and its channels: they "
               "stay as they are", net->about.mesh);
    }
  else
    {
      net->changed = true;
      net->due     = nets_now(nets) +
                     nets_wait(&net->wait, nets->config.retry);
      pnut_log(nets->module, PNUT_LOG_WARNING,
               "%s: cannot save what it is and its channels: %d",
               net->about.mesh, ret);
    }

  if (listing)
    {
      nets_listed(net, ret);
    }

  if (saving)
    {
      nets_saved(net, ret);
    }

  /* Those that came while it was written */

  if (!net->writing && (net->list != NULL || net->save_done != NULL))
    {
      net->save_waits = false;
      ret = nets_write_about(net);
      if (ret < 0 && net->list != NULL)
        {
          nets_listed(net, ret);
        }

      if (ret < 0 && net->save_done != NULL)
        {
          nets_saved(net, ret);
        }
    }

  nets_go(nets);
}

static int nets_write_about(FAR struct mesh_net_s *net)
{
  FAR struct mesh_nets_s *nets = net->nets;
  FAR pnut_mesh_about_record_t *record = &nets->record;
  int ret;

  if (net->newer)
    {
      return -ENOTSUP;
    }

  *record = net->about;
  if (net->list != NULL)
    {
      record->channels_count = net->list->channels_count;
      memcpy(record->channels, net->list->channels,
             sizeof(record->channels));
    }

  ret = mesh_files_write_about(&nets->files, record, nets_about_written,
                               net);
  if (ret < 0)
    {
      return ret;
    }

  net->writing = true;
  net->listing = net->list != NULL;
  net->changed = false;
  return 0;
}

/****************************************************************************
 * Name: nets_nodes_written, nets_write_nodes
 *
 * Description:
 *   A mesh's nodes on the flash, a piece at a time, while the table goes on
 *   changing.  A node that went meanwhile may have been left out of what was
 *   written: then from the beginning.
 *
 ****************************************************************************/

static size_t nets_next(FAR void *arg, FAR uint32_t *place,
                        FAR pnut_mesh_node_record_t *nodes, size_t max)
{
  FAR struct mesh_net_s *net = arg;

  return mesh_nodes_records(&net->nodes, place, nodes, max);
}

static void nets_write_nodes(FAR struct mesh_net_s *net);

static void nets_nodes_failed(FAR struct mesh_net_s *net, int ret)
{
  FAR struct mesh_nets_s *nets = net->nets;

  if (ret == -ENOTSUP)
    {
      net->nodes_newer = true;
      pnut_log(nets->module, PNUT_LOG_WARNING,
               "%s: a newer system wrote its nodes: they stay as they are",
               net->about.mesh);
      return;
    }

  mesh_nodes_unsaved(&net->nodes, nets_now(nets));
  pnut_log(nets->module, net->nodes_failing ? PNUT_LOG_DEBUG :
                                              PNUT_LOG_WARNING,
           "%s: cannot save its nodes: %d", net->about.mesh, ret);
  net->nodes_failing = true;
}

static void nets_nodes_written(FAR void *arg, int ret)
{
  FAR struct mesh_net_s *net = arg;
  FAR struct mesh_nets_s *nets = net->nets;

  if (!nets->started)
    {
      return;
    }

  net->nodes_writing = false;
  if (ret == -EAGAIN)
    {
      nets_write_nodes(net);
    }
  else if (ret < 0)
    {
      nets_nodes_failed(net, ret);
    }
  else
    {
      net->nodes_failing = false;
    }

  nets_go(nets);
}

static void nets_write_nodes(FAR struct mesh_net_s *net)
{
  FAR struct mesh_nets_s *nets = net->nets;
  int ret;

  mesh_nodes_saving(&net->nodes, nets_now(nets));
  ret = mesh_files_write_nodes(&nets->files, net->about.mesh,
                               net->nodes.count, nets_next,
                               nets_nodes_written, net);
  net->nodes_writing = ret >= 0;
  if (ret < 0)
    {
      nets_nodes_failed(net, ret);
    }
}

/****************************************************************************
 * Name: nets_nodes_read, nets_read_nodes
 *
 * Description:
 *   A mesh's nodes from their file.  Damaged, what was before the damage is
 *   good; and any fault of the flash that stays is no reason to go without
 *   the mesh.
 *
 ****************************************************************************/

static void nets_node(FAR void *arg,
                      FAR const pnut_mesh_node_record_t *nodes,
                      size_t count)
{
  FAR struct mesh_net_s *net = arg;
  size_t i;

  for (i = 0; i < count && net->nets->started; i++)
    {
      mesh_nodes_load(&net->nodes, &nodes[i]);
    }
}

static void nets_read_nodes(FAR struct mesh_net_s *net);

static void nets_nodes_read(FAR void *arg, int ret)
{
  FAR struct mesh_net_s *net = arg;
  FAR struct mesh_nets_s *nets = net->nets;

  if (!nets->started)
    {
      return;
    }

  net->reading = false;
  switch (ret)
    {
      case 0:
      case -ENOENT:
      case -ESTALE:
        break;

      case -ENOTSUP:
        nets_nodes_failed(net, ret);
        break;

      case -EBADMSG:
        pnut_log(nets->module, PNUT_LOG_WARNING,
                 "%s: the file of its nodes is damaged", net->about.mesh);
        break;

      default:
        pnut_log(nets->module, PNUT_LOG_WARNING,
                 "%s: cannot read its nodes: %d", net->about.mesh, ret);
        if (++net->tries < MESH_NETS_TRIES)
          {
            net->read_due = nets_now(nets) +
                            ((uint64_t)nets->config.read <<
                             (net->tries - 1));
            nets_go(nets);
            return;
          }
        break;
    }

  net->loaded = true;
  pnut_log(nets->module, PNUT_LOG_INFO, "%s: %u nodes, %u channels",
           net->about.mesh, (unsigned)net->nodes.count,
           (unsigned)net->about.channels_count);
  nets->config.ops->loaded(nets->config.arg, net);
  nets_go(nets);
}

static void nets_read_nodes(FAR struct mesh_net_s *net)
{
  int ret = mesh_files_read_nodes(&net->nets->files, net->about.mesh,
                                  nets_node, nets_nodes_read, net);

  net->reading = ret >= 0;
  if (ret < 0)
    {
      net->read_due = nets_now(net->nets) + net->nets->config.read;
    }
}

/****************************************************************************
 * Name: nets_new
 *
 * Description:
 *   A place for one more mesh.
 *
 ****************************************************************************/

static int nets_new(FAR struct mesh_nets_s *nets, FAR const char *mesh,
                    FAR struct mesh_net_s **netp)
{
  FAR struct mesh_net_s *net;
  int ret;

  if (nets->count == MESH_NETS_MAX)
    {
      return -ENOSPC;
    }

  net = calloc(1, sizeof(*net));
  if (net == NULL)
    {
      return -ENOMEM;
    }

  ret = mesh_nodes_init(&net->nodes, nets->config.nodes);
  if (ret < 0)
    {
      free(net);
      return ret;
    }

  net->nets = nets;
  strlcpy(net->about.mesh, mesh, sizeof(net->about.mesh));
  mesh_files_digits(mesh, net->digits);
  nets->nets[nets->count++] = net;
  *netp = net;
  return 0;
}

/****************************************************************************
 * Name: nets_about, nets_abouts_read, nets_read_abouts
 *
 * Description:
 *   The about records there are.  One that does not read is a mesh that
 *   nobody can name: it is known again once its provider attaches.
 *
 ****************************************************************************/

static void nets_about(FAR void *arg, FAR const char *digits, int ret,
                       FAR const pnut_mesh_about_record_t *about)
{
  FAR struct mesh_nets_s *nets = arg;
  FAR struct mesh_net_s *net;

  if (!nets->started)
    {
      return;
    }

  if (about != NULL)
    {
      net = mesh_nets_find(nets, about->mesh);
      ret = net != NULL ? 0 : nets_new(nets, about->mesh, &net);
      if (ret == 0)
        {
          net->about  = *about;
          net->listed = true;
        }
    }

  if (ret < 0)
    {
      pnut_log(nets->module, PNUT_LOG_WARNING,
               "What the mesh of the files %s is cannot be read: %d", digits,
               ret);
    }
}

static void nets_abouts_read(FAR void *arg, int ret)
{
  FAR struct mesh_nets_s *nets = arg;
  uint32_t ms;

  if (!nets->started)
    {
      return;
    }

  nets->reading = false;
  if (ret < 0 && ret != -E2BIG)
    {
      ms          = nets_wait(&nets->wait, nets->config.retry);
      nets->again = nets_now(nets) + ms;
      pnut_log(nets->module, PNUT_LOG_WARNING,
               "Cannot read which meshes there are: %d; again in %u ms", ret,
               (unsigned)ms);
      nets_go(nets);
      return;
    }

  if (ret == -E2BIG)
    {
      pnut_log(nets->module, PNUT_LOG_WARNING,
               "More meshes on the flash than there is room for: %d used",
               MESH_NETS_MAX);
    }

  nets->known = true;
  nets->config.ops->known(nets->config.arg);
  nets_go(nets);
}

static void nets_read_abouts(FAR struct mesh_nets_s *nets)
{
  int ret = mesh_files_read_abouts(&nets->files, nets_about,
                                   nets_abouts_read, nets);

  nets->reading = ret >= 0;
  if (ret < 0)
    {
      nets->again = nets_now(nets) +
                    nets_wait(&nets->wait, nets->config.retry);
    }
}

/****************************************************************************
 * Name: nets_last
 *
 * Description:
 *   The last writes of a mesh, before the program stops: what is not on the
 *   flash once a write that is under way is done.
 *
 * Returned Value:
 *   Whether one is under way.
 *
 ****************************************************************************/

static bool nets_last(FAR struct mesh_net_s *net)
{
  FAR struct mesh_nets_s *nets = net->nets;

  if (!net->writing && net->changed && !net->last)
    {
      net->last = true;
      nets_write_about(net);
    }

  if (net->loaded && !net->nodes_writing && !net->nodes_newer &&
      !net->nodes_last && mesh_nodes_due(&net->nodes, nets_now(nets)) >= 0)
    {
      net->nodes_last = true;
      nets_write_nodes(net);
    }

  return net->writing || net->nodes_writing;
}

static bool nets_finished(FAR struct mesh_nets_s *nets)
{
  bool busy = false;
  int i;

  for (i = 0; i < nets->count; i++)
    {
      busy |= nets_last(nets->nets[i]);
    }

  return !busy;
}

/****************************************************************************
 * Name: nets_do
 *
 * Description:
 *   What is due of a mesh, done.
 *
 * Returned Value:
 *   When it is to be looked at next, or NETS_NEVER.
 *
 ****************************************************************************/

static uint64_t nets_do(FAR struct mesh_net_s *net, uint64_t now)
{
  uint64_t due = NETS_NEVER;
  int32_t ms;

  if (!net->loaded)
    {
      if (!net->reading && net->read_due <= now)
        {
          nets_read_nodes(net);
        }

      return net->reading ? NETS_NEVER : net->read_due;
    }

  if (net->changed && !net->writing && !net->newer)
    {
      if (net->due <= now && nets_write_about(net) < 0)
        {
          net->due = now + nets_wait(&net->wait, net->nets->config.retry);
        }

      due = net->writing ? NETS_NEVER : net->due;
    }

  if (!net->nodes_writing && !net->nodes_newer)
    {
      ms = mesh_nodes_due(&net->nodes, now);
      if (ms == 0)
        {
          nets_write_nodes(net);
          ms = net->nodes_writing ? -1 : mesh_nodes_due(&net->nodes, now);
        }

      if (ms >= 0 && now + ms < due)
        {
          due = now + ms;
        }
    }

  return due;
}

/****************************************************************************
 * Name: nets_go
 *
 * Description:
 *   All that is due, and the one timer for what is not: one that runs and
 *   ends before it is left, since it looks at everything anew.
 *
 ****************************************************************************/

static void nets_timer(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct mesh_nets_s *nets = arg;

  nets->timer = NULL;
  nets_go(nets);
}

static void nets_go(FAR struct mesh_nets_s *nets)
{
  uint64_t now = nets_now(nets);
  uint64_t due = NETS_NEVER;
  uint64_t at;
  int i;

  if (!nets->started)
    {
      return;                     /* Stopped from inside a handler */
    }

  if (nets->finishing)
    {
      if (nets_finished(nets))
        {
          nets->finishing = false;
          nets->config.ops->finished(nets->config.arg);
        }

      return;
    }

  if (!nets->known)
    {
      if (!nets->reading && nets->again <= now)
        {
          nets_read_abouts(nets);
        }

      due = nets->reading ? NETS_NEVER : nets->again;
    }

  for (i = 0; i < nets->count && nets->known; i++)
    {
      at  = nets_do(nets->nets[i], now);
      due = at < due ? at : due;
    }

  if (nets->timer != NULL && (due == NETS_NEVER || due < nets->due))
    {
      pnut_timer_cancel(nets->module->loop, nets->timer);
      nets->timer = NULL;
    }

  if (nets->timer != NULL || due == NETS_NEVER)
    {
      return;
    }

  nets->due = due;
  if (pnut_timer_start(nets->module->loop, due > now ? due - now : 1, 0,
                       nets_timer, nets, &nets->timer) < 0)
    {
      nets->timer = NULL;
      pnut_log(nets->module, PNUT_LOG_ERROR,
               "No timer: the meshes' files wait for the next change");
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_nets_start, mesh_nets_stop, mesh_nets_deinit
 ****************************************************************************/

void mesh_nets_start(FAR struct mesh_nets_s *nets,
                     FAR struct pnut_module_s *module,
                     FAR const struct mesh_nets_config_s *config)
{
  FAR struct mesh_nets_config_s *c = &nets->config;

  memset(nets, 0, sizeof(*nets));
  nets->module = module;
  *c           = *config;
  c->soon      = c->soon != 0 ? c->soon : MESH_NETS_SOON;
  c->retry     = c->retry != 0 ? c->retry : MESH_NETS_RETRY;
  c->read      = c->read != 0 ? c->read : MESH_NETS_READ;
  mesh_files_init(&nets->files, module->loop, config->dir);
  nets->started = true;
  nets_go(nets);
}

void mesh_nets_stop(FAR struct mesh_nets_s *nets)
{
  if (!nets->started)
    {
      return;
    }

  nets->started = false;
  if (nets->timer != NULL)
    {
      pnut_timer_cancel(nets->module->loop, nets->timer);
      nets->timer = NULL;
    }
}

void mesh_nets_deinit(FAR struct mesh_nets_s *nets)
{
  FAR struct mesh_net_s *net;
  int i;

  for (i = 0; i < nets->count; i++)
    {
      net = nets->nets[i];
      mesh_nodes_free(&net->nodes);
      free(net->list);
      free(net);
    }

  nets->count = 0;
}

/****************************************************************************
 * Name: mesh_nets_finish
 ****************************************************************************/

int mesh_nets_finish(FAR struct mesh_nets_s *nets)
{
  if (!nets->started || nets_finished(nets))
    {
      return 0;
    }

  nets->finishing = true;
  return -EINPROGRESS;
}

/****************************************************************************
 * Name: mesh_nets_find, mesh_nets_add
 ****************************************************************************/

FAR struct mesh_net_s *mesh_nets_find(FAR const struct mesh_nets_s *nets,
                                      FAR const char *mesh)
{
  int i;

  for (i = 0; i < nets->count; i++)
    {
      if (strcmp(nets->nets[i]->about.mesh, mesh) == 0)
        {
          return nets->nets[i];
        }
    }

  return NULL;
}

int mesh_nets_add(FAR struct mesh_nets_s *nets, FAR const char *mesh,
                  FAR struct mesh_net_s **netp)
{
  char digits[MESH_FILES_DIGITS];
  int ret;
  int i;

  if (!nets->started || !nets->known)
    {
      return -EAGAIN;
    }

  if (mesh[0] == '\0' || strlen(mesh) >= sizeof(nets->record.mesh))
    {
      return -EINVAL;
    }

  mesh_files_digits(mesh, digits);
  for (i = 0; i < nets->count; i++)
    {
      if (strcmp(nets->nets[i]->digits, digits) == 0)
        {
          return -EEXIST;
        }
    }

  ret = nets_new(nets, mesh, netp);
  if (ret == 0)
    {
      nets_go(nets);
    }

  return ret;
}

/****************************************************************************
 * Name: mesh_nets_changed, mesh_nets_now, mesh_nets_heard
 ****************************************************************************/

void mesh_nets_changed(FAR struct mesh_net_s *net)
{
  if (!net->changed)
    {
      net->changed = true;
      net->due     = nets_now(net->nets) + net->nets->config.soon;
      nets_go(net->nets);
    }
}

void mesh_nets_now(FAR struct mesh_net_s *net)
{
  net->changed = true;
  net->due     = nets_now(net->nets);
  nets_go(net->nets);
}

void mesh_nets_heard(FAR struct mesh_net_s *net)
{
  nets_go(net->nets);
}

/****************************************************************************
 * Name: mesh_nets_list, mesh_nets_save
 ****************************************************************************/

/* Whether a mesh's channels are these already, on the flash too: nothing of
 * the record waits to be written, which may be that one of them went
 */

static bool nets_same(FAR const struct mesh_net_s *net,
                      FAR const pnut_mesh_provider_channels_request_t *in)
{
  FAR const pnut_mesh_channel_t *a = net->about.channels;
  FAR const pnut_mesh_channel_t *b = in->channels;
  int i;

  if (!net->listed || net->changed || net->writing ||
      net->about.channels_count != in->channels_count)
    {
      return false;
    }

  for (i = 0; i < in->channels_count && a[i].kind == b[i].kind &&
       strcmp(a[i].id, b[i].id) == 0 && strcmp(a[i].name, b[i].name) == 0;
       i++)
    {
    }

  return i == in->channels_count;
}

int mesh_nets_list(FAR struct mesh_net_s *net,
                   FAR const pnut_mesh_provider_channels_request_t *in,
                   mesh_nets_done_t done, FAR void *arg)
{
  int ret = 0;

  if (net->list != NULL)
    {
      return -EBUSY;
    }

  if (net->newer)
    {
      return -ENOTSUP;
    }

  if (nets_same(net, in))
    {
      return -EALREADY;
    }

  net->list = malloc(sizeof(*net->list));
  if (net->list == NULL)
    {
      return -ENOMEM;
    }

  *net->list     = *in;
  net->list_done = done;
  net->list_arg  = arg;
  if (!net->writing)
    {
      ret = nets_write_about(net);
    }

  if (ret < 0)
    {
      free(net->list);
      net->list = NULL;
    }

  return ret;
}

int mesh_nets_save(FAR struct mesh_net_s *net, mesh_nets_done_t done,
                   FAR void *arg)
{
  int ret;

  if (net->save_done != NULL)
    {
      return -EBUSY;
    }

  if (net->newer)
    {
      return -ENOTSUP;
    }

  net->save_waits = net->writing;
  if (!net->writing)
    {
      ret = nets_write_about(net);
      if (ret < 0)
        {
          return ret;
        }
    }

  net->save_done = done;
  net->save_arg  = arg;
  return 0;
}

/****************************************************************************
 * Name: mesh_nets_when
 ****************************************************************************/

struct mesh_when_s mesh_nets_when(FAR const struct mesh_nets_s *nets)
{
  struct mesh_when_s when;

  when.clock = time(NULL);
  when.ms    = nets_now(nets);
  return when;
}
