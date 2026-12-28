/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org> */

/* agent-hurd.c — the /agent translator on GNU/Hurd, using TRIVFS
 * (same pattern as data-base-translator / neuron-translator — proven
 * to work in this VM).  /agent is a single file node:
 *
 *   write a JSON task line → submits to /orchestrate agent loop
 *   read → returns status JSON (state, turn, response excerpt)
 *
 * Sub-commands embedded in the written line:
 *   {"task":"..."}       submit an agent task
 *   {"budget":N}         set compute budget
 *   {"tools":true}       show tool allowlist
 *   {"trace":true}       show trace
 *   anything else        treated as a plain-text task
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#if ON_HURD == 1

#include <mach/port.h>
typedef mach_port_t *processor_name_array_t;

#include <hurd.h>
#include <hurd/ports.h>
#include <hurd/trivfs.h>
#include <hurd/fsys.h>

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "agent-core.h"

#ifndef VERSION
# ifdef PACKAGE_VERSION
#  define VERSION PACKAGE_VERSION
# else
#  define VERSION "0.1.0"
# endif
#endif

/* trivfs control structure from trivfs_startup */
struct trivfs_control *fsys;

/* Globals expected by libtrivfs (declared extern in hurd/trivfs.h). */
int trivfs_fstype = 0;
int trivfs_fsid = 0;
int trivfs_support_read = 1;
int trivfs_support_write = 0;
int trivfs_support_exec = 0;
int trivfs_support_mmap = 0;
int trivfs_allow_open = 0;

void
trivfs_modify_stat (struct trivfs_protid *cred, io_statbuf_t *st)
{
    (void) cred;
    /* Present the node as a read-only regular file. */
    st->st_mode = S_IFREG | 0444;
    st->st_size = 0;
}

error_t
trivfs_goaway (struct trivfs_control *cntl, int flags)
{
    (void) cntl; (void) flags;
    return 0;
}

/* per-open state: line assembly buffer + read cursor */
struct peropen {
    char line[AGENT_MAX_LINE];
    size_t line_len;
    char snapshot[AGENT_MAX_LINE];
    size_t snapshot_len;
    loff_t file_pointer;
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

/* Render the current node content into BUF. */
static size_t
render (char *buf, size_t cap)
{
    char st[1024];
    agent_status_json (st, sizeof st);
    if (cap == 0)
        return 0;
    size_t n = 0;
    int w;
    /* clamp après chaque snprintf : sa valeur de retour est la
     * longueur voulue, pas écrite — ne jamais dépasser cap. */
    w = snprintf (buf, cap,
        "=== /agent status ===\n%s\n"
        "=== response ===\n%s\n"
        "=== tools ===\n", st, g_agent.response);
    if (w < 0)
        return 0;
    n = (size_t) w < cap ? (size_t) w : cap - 1;
    char tools[2048];
    agent_tools_json (tools, sizeof tools);
    w = snprintf (buf + n, cap - n, "%s\n", tools);
    if (w > 0)
        n += (size_t) w < cap - n ? (size_t) w : cap - 1 - n;
    if (n >= cap)
        n = cap - 1;
    w = snprintf (buf + n, cap - n,
        "=== trace (%d lines) ===\n", g_agent.ntrace);
    if (w > 0)
        n += (size_t) w < cap - n ? (size_t) w : cap - 1 - n;
    if (n >= cap)
        n = cap - 1;
    char tr[AGENT_MAX_LINE];
    size_t tl = agent_trace_ndjson (tr, sizeof tr);
    if (tl > 0 && n + tl < cap)
      { memcpy (buf + n, tr, tl); n += tl; }
    return n;
}

static void
process_line (struct peropen *pod, const char *line, size_t len)
{
    char cmd[AGENT_MAX_LINE];
    size_t l = len < sizeof cmd - 1 ? len : sizeof cmd - 1;
    memcpy (cmd, line, l);
    cmd[l] = '\0';

    if (strncmp (cmd, "{\"budget\":", 10) == 0)
      {
        g_agent.budget = atoll (cmd + 10);
      }
    else if (strcmp (cmd, "{\"tools\":true}") == 0
             || strcmp (cmd, "tools") == 0)
      {
        /* just re-render, tools are in the snapshot */
      }
    else
      {
        /* Submit as agent task (strip JSON wrapper if present) */
        const char *task = cmd;
        if (strncmp (cmd, "{\"task\":\"", 9) == 0)
          {
            task = cmd + 9;
            const char *end = strrchr (task, '"');
            if (end != NULL && end > task)
                ((char *) end)[0] = '\0';
            /* unescape \" */
            char unesc[AGENT_MAX_LINE];
            size_t u = 0;
            for (const char *p = task; *p && u < sizeof unesc - 1; p++)
              {
                if (p[0] == '\\' && p[1] == '"')
                    { unesc[u++] = '"'; p++; }
                else
                    unesc[u++] = *p;
              }
            unesc[u] = '\0';
            snprintf (g_agent.prompt, sizeof g_agent.prompt, "%s", unesc);
          }
        else
          {
            snprintf (g_agent.prompt, sizeof g_agent.prompt, "%s", task);
          }
        /* Run the session synchronously (single-threaded server) */
        agent_submit (g_agent.prompt);
      }

    pod->snapshot_len = render (pod->snapshot, sizeof pod->snapshot);
    pod->file_pointer = 0;
}

/* --- trivfs hooks --------------------------------------------------- */

kern_return_t
trivfs_S_io_read (struct trivfs_protid *cred, mach_port_t reply,
                  mach_msg_type_name_t replytype, data_t *data,
                  mach_msg_type_number_t *datalen, loff_t offs,
                  vm_size_t amount)
{
    (void) reply; (void) replytype;
    if (cred == NULL)
        return EOPNOTSUPP;
    struct peropen *pod = cred->po->hook;
    if (offs == -1)
        offs = pod->file_pointer;
    if ((uintmax_t) offs >= pod->snapshot_len)
      { *datalen = 0; return 0; }
    if (amount > pod->snapshot_len - (size_t) offs)
        amount = pod->snapshot_len - (size_t) offs;
    if (*datalen < amount)
      {
        *data = mmap (0, amount, PROT_READ | PROT_WRITE,
                     MAP_ANON | MAP_PRIVATE, -1, 0);
        if (*data == MAP_FAILED)
            return ENOMEM;
      }
    memcpy (*data, pod->snapshot + offs, amount);
    *datalen = (mach_msg_type_number_t) amount;
    if (offs == pod->file_pointer)
        pod->file_pointer += (loff_t) amount;
    return 0;
}

kern_return_t
trivfs_S_io_write (struct trivfs_protid *cred, mach_port_t reply,
                   mach_msg_type_name_t replytype, const_data_t data,
                   mach_msg_type_number_t datalen, loff_t offs,
                   vm_size_t *amount)
{
    (void) reply; (void) replytype; (void) offs;
    if (cred == NULL)
        return EOPNOTSUPP;
    struct peropen *pod = cred->po->hook;
    pthread_mutex_lock (&g_lock);
    for (mach_msg_type_number_t i = 0; i < datalen; i++)
      {
        if (data[i] == '\n')
          {
            process_line (pod, pod->line, pod->line_len);
            pod->line_len = 0;
            *amount = (vm_size_t) (i + 1);
            pthread_mutex_unlock (&g_lock);
            return 0;
          }
        if (pod->line_len < sizeof pod->line - 1)
            pod->line[pod->line_len++] = data[i];
      }
    *amount = (vm_size_t) datalen;
    pthread_mutex_unlock (&g_lock);
    return 0;
}

kern_return_t
trivfs_S_io_seek (struct trivfs_protid *cred, mach_port_t reply,
                 mach_msg_type_name_t replytype, loff_t offs, int whence,
                 loff_t *newoffs)
{
    (void) reply; (void) replytype;
    if (cred == NULL)
        return EOPNOTSUPP;
    struct peropen *pod = cred->po->hook;
    loff_t base;
    switch (whence)
      {
      case SEEK_SET: base = 0; break;
      case SEEK_CUR: base = pod->file_pointer; break;
      case SEEK_END: base = (loff_t) pod->snapshot_len; break;
      default: return EINVAL;
      }
    loff_t np = base + offs;
    if (np < 0)
        return EINVAL;
    pod->file_pointer = np;
    *newoffs = np;
    return 0;
}

kern_return_t
trivfs_S_io_readable (struct trivfs_protid *cred, mach_port_t reply,
                     mach_msg_type_name_t replytype, vm_size_t *amount)
{
    (void) reply; (void) replytype;
    if (cred == NULL)
        return EOPNOTSUPP;
    struct peropen *pod = cred->po->hook;
    *amount = pod->file_pointer < (loff_t) pod->snapshot_len
              ? pod->snapshot_len - (size_t) pod->file_pointer : 0;
    return 0;
}

kern_return_t
trivfs_S_io_set_all_openmodes (struct trivfs_protid *cred,
                               mach_port_t reply,
                               mach_msg_type_name_t replytype,
                               int all)
{
    (void) cred; (void) reply; (void) replytype; (void) all;
    return 0;
}

kern_return_t
trivfs_S_io_mod_owner (struct trivfs_protid *cred, mach_port_t reply,
                      mach_msg_type_name_t replytype, pid_t owner)
{
    (void) cred; (void) reply; (void) replytype; (void) owner;
    return 0;
}

kern_return_t
trivfs_S_io_get_openmodes (struct trivfs_protid *cred, mach_port_t reply,
                          mach_msg_type_name_t replytype, int *bits)
{
    (void) reply; (void) replytype;
    if (cred == NULL)
        return EOPNOTSUPP;
    *bits = cred->po->openmodes;
    return 0;
}

kern_return_t
trivfs_S_io_get_owner (struct trivfs_protid *cred, mach_port_t reply,
                      mach_msg_type_name_t replytype, pid_t *owner)
{
    (void) reply; (void) replytype;
    if (cred == NULL)
        return EOPNOTSUPP;
    *owner = cred->po->openmodes & O_WRITE ? getpid () : 0;
    return 0;
}

kern_return_t
trivfs_S_io_getopenfrd (struct trivfs_protid *cred, mach_port_t reply,
                       mach_msg_type_name_t replytype, int *flags)
{
    (void) reply; (void) replytype;
    if (cred == NULL)
        return EOPNOTSUPP;
    *flags = 0;
    return 0;
}

kern_return_t
trivfs_S_io_stat (struct trivfs_protid *cred, mach_port_t reply,
                 mach_msg_type_name_t replytype, io_statbuf_t *st)
{
    (void) cred; (void) reply; (void) replytype;
    memset (st, 0, sizeof *st);
    return 0;
}

kern_return_t
trivfs_S_fsys_init (struct trivfs_protid *cred, mach_port_t reply,
                   mach_msg_type_name_t replytype, mach_port_t control,
                   mach_port_t *realnode)
{
    (void) cred; (void) reply; (void) replytype;
    *realnode = control;
    return 0;
}

void *
trivfs_S_io_map (struct trivfs_protid *cred, mach_port_t reply,
                 mach_msg_type_name_t replytype, vm_address_t offset,
                 vm_size_t size, vm_prot_t prot, vm_prot_t maxprot,
                 vm_inherit_t inheritance, int shared,
                 memory_object_t pager, vm_offset_t pagesize)
{
    (void) cred; (void) reply; (void) replytype; (void) offset;
    (void) size; (void) prot; (void) maxprot; (void) inheritance;
    (void) shared; (void) pager; (void) pagesize;
    return NULL;
}

kern_return_t
trivfs_S_io_map_cntl (struct trivfs_protid *cred, mach_port_t reply,
                     mach_msg_type_name_t replytype, vm_offset_t *off,
                     vm_size_t *len)
{
    (void) cred; (void) reply; (void) replytype; (void) off; (void) len;
    return EOPNOTSUPP;
}

kern_return_t
trivfs_S_io_revoke (struct trivfs_protid *cred, mach_port_t reply,
                   mach_msg_type_name_t replytype)
{
    (void) cred; (void) reply; (void) replytype;
    return 0;
}

kern_return_t
trivfs_S_trivfs_fsys_reply (mach_port_t reply, mach_msg_type_name_t replytype,
                            kern_return_t err)
{
    (void) reply; (void) replytype; (void) err;
    return 0;
}

kern_return_t
trivfs_S_io_select (struct trivfs_protid *cred, mach_port_t reply,
                   mach_msg_type_name_t replytype, int *type)
{
    (void) cred; (void) reply; (void) replytype;
    *type = 0;
    return 0;
}

/* per-open allocation */
void *
trivfs_S_io_alloc (struct trivfs_peropen *po)
{
    struct peropen *pod = calloc (1, sizeof *pod);
    po->hook = pod;
    /* initial render */
    pod->snapshot_len = render (pod->snapshot, sizeof pod->snapshot);
    return po;
}

void
trivfs_S_io_dealloc (struct trivfs_peropen *po)
{
    free (po->hook);
}

/* --- main ------------------------------------------------------------ */

int
main (int argc, char **argv)
{
    (void) argc; (void) argv;
    g_agent.budget = AGENT_DEFAULT_BUDGET;
    g_agent.state = AGENT_IDLE;

    /* Parse args */
    for (int i = 1; i < argc; i++)
      {
        if (strcmp (argv[i], "--orchestrate") == 0 && i + 1 < argc)
            g_orchestrate = argv[++i];
        else if (strcmp (argv[i], "--db") == 0 && i + 1 < argc)
            g_db = argv[++i];
        else if (strcmp (argv[i], "-V") == 0
                 || strcmp (argv[i], "--version") == 0)
          { printf ("agent-translator %s\n", VERSION); return 0; }
      }

    mach_port_t bootstrap;
    task_get_bootstrap_port (mach_task_self (), &bootstrap);
    if (bootstrap == MACH_PORT_NULL)
        error (1, 0, "Must be started as a translator (settrans -a /agent ...)");

    error_t err = trivfs_startup (bootstrap, 0, 0, 0, 0, 0, &fsys);
    mach_port_deallocate (mach_task_self (), bootstrap);
    if (err)
        error (3, err, "Contacting parent failed");

    ports_manage_port_operations_one_thread (fsys->pi.bucket,
                                             trivfs_demuxer, 0);
    return 0;
}

#endif /* ON_HURD */
