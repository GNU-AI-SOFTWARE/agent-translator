/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org> */

/* agent-hurd.c — the /agent netfs translator on GNU/Hurd.
 *
 * Static tree (holistic agent node):
 *   /agent/            root directory
 *   /agent/prompt     (rw) write a JSON task → submit to /orchestrate
 *   /agent/status     (r)  session state JSON
 *   /agent/response   (r)  final answer of the last session
 *   /agent/trace      (r)  NDJSON trace, one line per turn
 *   /agent/tools      (r)  tool allowlist JSON
 *   /agent/budget     (rw) compute budget in bytes
 *   /agent/help       (r)  usage text
 *
 * Modeled on inference-translator/src/netfs-hooks.c (libnetfs API).
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#if ON_HURD == 1

#include <mach/port.h>
typedef mach_port_t *processor_name_array_t;

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <hurd.h>
#include <hurd/netfs.h>
#include <hurd/iohelp.h>
#include <error.h>

#include "agent-core.h"

/* libnetfs's struct node carries an opaque `struct netnode *nn`;
 * ours only needs the node name and whether the node accepts writes. */
struct netnode
{
    const char *name;
    int writable;
    struct node *node;          /* back-pointer to the libnetfs node */
};

#ifndef VERSION
# ifdef PACKAGE_VERSION
#  define VERSION PACKAGE_VERSION
# else
#  define VERSION "0.1.0"
# endif
#endif

/* --- libnetfs required variables ------------------------------------ */
char *netfs_server_name = "agent-translator";
char *netfs_server_version = VERSION;
int netfs_maxsymlinks = 0;

/* --- static tree ---------------------------------------------------- */

#define NNODES 7
static const char *node_names[NNODES] = {
    "prompt", "status", "response", "trace", "tools", "budget", "help"
};
static struct netnode g_root_nn = { "/", 0 };
static struct node *g_root;
static struct netnode g_child_nn[NNODES];
static struct node *g_children[NNODES];

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_worker_running;
static pthread_t g_worker;

static uint64_t
fnv1a (const char *s)
{
    uint64_t h = 14695981039346656037ULL;
    for (const unsigned char *p = (const unsigned char *) s; *p; p++)
      { h ^= *p; h *= 1099511628211ULL; }
    return h;
}

/* Render one node's content into BUF. */
static size_t
node_content (const char *name, char *buf, size_t cap)
{
    if (strcmp (name, "status") == 0)
      { agent_status_json (buf, cap); return strlen (buf); }
    if (strcmp (name, "response") == 0)
      { snprintf (buf, cap, "%s", g_agent.response); return strlen (buf); }
    if (strcmp (name, "trace") == 0)
      return agent_trace_ndjson (buf, cap);
    if (strcmp (name, "tools") == 0)
      { agent_tools_json (buf, cap); return strlen (buf); }
    if (strcmp (name, "budget") == 0)
      { snprintf (buf, cap, "%lld\n", g_agent.budget); return strlen (buf); }
    if (strcmp (name, "help") == 0)
      {
        snprintf (buf, cap,
            "agent-translator %s — /agent holistic node\n"
            "  echo '{\"task\":\"...\"}' > /agent/prompt\n"
            "  cat /agent/status /agent/response /agent/trace\n"
            "  cat /agent/tools   # allowlist\n"
            "  echo 2097152 > /agent/budget\n", VERSION);
        return strlen (buf);
      }
    snprintf (buf, cap, "%s", g_agent.prompt);
    return strlen (buf);
}

/* --- libnetfs callbacks -------------------------------------------- */

error_t
netfs_attempt_lookup (struct iouser *user, struct node *dir,
                      const char *name, struct node **np)
{
    (void) user;
    *np = NULL;
    if (strcmp (name, ".") == 0)
      { netfs_nref (dir); *np = dir; return 0; }
    if (strcmp (name, "..") == 0)
      {
        struct node *root = g_root;
        netfs_nref (root);
        pthread_mutex_unlock (&dir->lock);
        pthread_mutex_lock (&root->lock);
        *np = root;
        return 0;
      }
    for (int i = 0; i < NNODES; i++)
        if (strcmp (name, node_names[i]) == 0)
          {
            netfs_nref (g_children[i]);
            pthread_mutex_unlock (&dir->lock);
            pthread_mutex_lock (&g_children[i]->lock);
            *np = g_children[i];
            return 0;
          }
    return ENOENT;
}

error_t
netfs_attempt_getattr (struct iouser *cred, struct node *np,
                       struct stat *st)
{
    (void) cred;
    memset (st, 0, sizeof *st);
    struct netnode *nn = np->nn;
    if (nn == &g_root_nn)
      {
        st->st_mode = S_IFDIR | 0555;
        st->st_nlink = 2 + NNODES;
      }
    else
      {
        st->st_mode = S_IFREG | (nn->writable ? 0666 : 0444);
        st->st_nlink = 1;
      }
    st->st_ino = fnv1a (nn->name);
    return 0;
}

error_t
netfs_attempt_read (struct iouser *cred, struct node *np, loff_t offset,
                    size_t *len, void *data)
{
    (void) cred;
    struct netnode *nn = np->nn;
    if (nn == &g_root_nn)
        return EISDIR;

    char *tmp = malloc (AGENT_MAX_LINE);
    if (tmp == NULL)
        return ENOMEM;
    size_t total = node_content (nn->name, tmp, AGENT_MAX_LINE);
    if (offset < 0)
        offset = 0;
    if ((uint64_t) offset >= (uint64_t) total)
      { free (tmp); *len = 0; return 0; }
    size_t want = *len;
    if ((uint64_t) offset + want > (uint64_t) total)
        want = (size_t) (total - offset);
    memcpy (data, tmp + offset, want);
    free (tmp);
    *len = want;
    return 0;
}

error_t
netfs_attempt_write (struct iouser *cred, struct node *np, loff_t offset,
                     size_t *len, const void *data)
{
    (void) cred;
    (void) offset;
    struct netnode *nn = np->nn;
    if (nn == &g_root_nn)
        return EISDIR;
    if (!nn->writable)
        return EROFS;

    char line[AGENT_MAX_LINE];
    size_t l = *len < sizeof line - 1 ? *len : sizeof line - 1;
    memcpy (line, data, l);
    line[l] = '\0';
    while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r'))
        line[--l] = '\0';

    if (strcmp (nn->name, "prompt") == 0)
      {
        pthread_mutex_lock (&g_lock);
        if (!g_worker_running)
          {
            g_worker_running = 1;
            pthread_create (&g_worker, NULL,
                (void *(*)(void *)) agent_submit, strdup (line));
            pthread_detach (g_worker);
          }
        pthread_mutex_unlock (&g_lock);
        return 0;
      }
    if (strcmp (nn->name, "budget") == 0)
      {
        g_agent.budget = atoll (line);
        return 0;
      }
    return EROFS;
}

error_t
netfs_attempt_set_size (struct iouser *cred, struct node *np, loff_t size)
{
    (void) cred; (void) np; (void) size;
    return 0;
}

/* dirents for the root directory listing */
error_t
netfs_attempt_readdir (struct iouser *cred, struct node *dir,
                       loff_t offs, size_t size, void *data,
                       size_t *datacnt)
{
    (void) cred;
    if (dir->nn != &g_root_nn)
        return ENOTDIR;
    char *buf = data;
    size_t o = 0;
    /* skip "." and ".." entries handled by libnetfs defaults; just list children */
    for (int i = 0; i < NNODES && o + 64 < size; i++)
      {
        struct dirent *d = (struct dirent *) (buf + o);
        d->d_fileno = fnv1a (node_names[i]);
        d->d_reclen = sizeof (struct dirent) + strlen (node_names[i]) + 1;
        d->d_type = DT_REG;
        strcpy (d->d_name, node_names[i]);
        o += d->d_reclen;
      }
    *datacnt = o;
    (void) offs;
    return 0;
}

/* --- startup --------------------------------------------------------- */

/* Stub callbacks required by libnetfs (frozen tree, refuse mutations) */
void netfs_node_norefs (struct node *np) { (void) np; }
void netfs_try_dropping_softrefs (struct node *np) { (void) np; }
struct iouser *netfs_make_user (uid_t *uids, int nuids, uid_t *gids, int ngids)
{
    struct iouser *user = NULL;
    iohelp_create_complex_iouser (&user, uids, nuids, gids, ngids);
    return user;
}
error_t netfs_attempt_chown (struct iouser *c, struct node *n, uid_t u, uid_t g)
{ (void)c;(void)n;(void)u;(void)g; return EOPNOTSUPP; }
error_t netfs_attempt_chauthor (struct iouser *c, struct node *n, uid_t a)
{ (void)c;(void)n;(void)a; return EOPNOTSUPP; }
error_t netfs_attempt_chmod (struct iouser *c, struct node *n, mode_t m)
{ (void)c;(void)n;(void)m; return EOPNOTSUPP; }
error_t netfs_attempt_chflags (struct iouser *c, struct node *n, int f)
{ (void)c;(void)n;(void)f; return EOPNOTSUPP; }
error_t netfs_attempt_utimes (struct iouser *c, struct node *n,
                             struct timespec *a, struct timespec *m)
{ (void)c;(void)n;(void)a;(void)m; return EOPNOTSUPP; }
error_t netfs_attempt_mksymlink (struct iouser *c, struct node *n, const char *name)
{ (void)c;(void)n;(void)name; return EOPNOTSUPP; }
error_t netfs_attempt_mkdev (struct iouser *c, struct node *n, mode_t t, dev_t i)
{ (void)c;(void)n;(void)t;(void)i; return EOPNOTSUPP; }
error_t netfs_attempt_unlink (struct iouser *u, struct node *d, const char *name)
{ (void)u;(void)d;(void)name; return EOPNOTSUPP; }
error_t netfs_attempt_rename (struct iouser *u, struct node *fd, const char *fn,
                              struct node *td, const char *tn, int ex)
{ (void)u;(void)fd;(void)fn;(void)td;(void)tn;(void)ex; return EOPNOTSUPP; }
error_t netfs_attempt_mkdir (struct iouser *u, struct node *d, const char *n, mode_t m)
{ (void)u;(void)d;(void)n;(void)m; return EROFS; }
error_t netfs_attempt_rmdir (struct iouser *u, struct node *d, const char *n)
{ (void)u;(void)d;(void)n; return EROFS; }
error_t netfs_attempt_link (struct iouser *u, struct node *d, struct node *f,
                          const char *n, int ex)
{ (void)u;(void)d;(void)f;(void)n;(void)ex; return EOPNOTSUPP; }
error_t netfs_attempt_mkfile (struct iouser *u, struct node *d, mode_t m, struct node **np)
{ (void)u;(void)d;(void)m;(void)np; return EROFS; }
error_t netfs_attempt_create_file (struct iouser *u, struct node *d,
                                 const char *n, mode_t m, struct node **np)
{ (void)u;(void)d;(void)n;(void)m;(void)np; return EROFS; }
error_t netfs_attempt_readlink (struct iouser *u, struct node *np, char *buf)
{ (void)u;(void)np;(void)buf; return EINVAL; }
error_t netfs_attempt_sync (struct iouser *c, struct node *np, int wait)
{ (void)c;(void)np;(void)wait; return 0; }
error_t netfs_attempt_syncfs (struct iouser *c, int wait)
{ (void)c;(void)wait; return 0; }
error_t netfs_attempt_statfs (struct iouser *cred, struct node *np,
                              fsys_statfsbuf_t *st)
{ (void)cred;(void)np; memset(st, 0, sizeof *st); return 0; }

/* Additional libnetfs hooks */
error_t
netfs_validate_stat (struct node *np, struct iouser *cred)
{
    (void) cred;
    struct netnode *nn = np->nn;
    memset (&np->nn_stat, 0, sizeof np->nn_stat);
    np->nn_stat.st_ino = (ino_t) fnv1a (nn->name);
    np->nn_stat.st_blksize = 4096;
    if (nn == &g_root_nn)
      { np->nn_stat.st_mode = S_IFDIR | 0555; np->nn_stat.st_nlink = 2 + NNODES; }
    else
      { np->nn_stat.st_mode = S_IFREG | (nn->writable ? 0666 : 0444); np->nn_stat.st_nlink = 1; }
    return 0;
}

error_t
netfs_report_access (struct iouser *cred, struct node *np, int *types)
{
    (void) cred;
    *types = O_RDONLY | (np->nn->writable ? O_WRONLY : 0);
    return 0;
}

error_t
netfs_check_open_permissions (struct iouser *user, struct node *np,
                              int flags, int newnode)
{
    (void) user; (void) np; (void) flags; (void) newnode;
    return 0;
}

error_t
netfs_get_dirents (struct iouser *cred, struct node *dir, int entry,
                   int nentries, char **data,
                   mach_msg_type_number_t *datacnt, vm_size_t bufsize,
                   int *amt)
{
    (void) cred; (void) bufsize;
    *amt = 0; *datacnt = 0;
    if (dir->nn != &g_root_nn)
      { pthread_mutex_unlock (&dir->lock); return ENOTDIR; }
    int total = 2 + NNODES;
    if (entry >= total || nentries == 0)
      { pthread_mutex_unlock (&dir->lock); return 0; }
    char *buf = malloc (4096);
    if (!buf) { pthread_mutex_unlock (&dir->lock); return ENOMEM; }
    size_t o = 0;
    const char *names[NNODES + 2] = { ".", "..", "prompt", "status", "response",
                                      "trace", "tools", "budget", "help" };
    int i;
    for (i = entry; i < total && o + 64 < 4096; i++)
      {
        struct dirent *d = (struct dirent *) (buf + o);
        d->d_fileno = fnv1a (names[i]);
        d->d_reclen = sizeof (struct dirent) + strlen (names[i]) + 1;
        d->d_type = (i < 2) ? DT_DIR : DT_REG;
        strcpy (d->d_name, names[i]);
        o += d->d_reclen;
      }
    *data = buf;
    *datacnt = (mach_msg_type_number_t) o;
    *amt = (i > entry) ? 1 : 0;
    pthread_mutex_unlock (&dir->lock);
    return 0;
}

int agent_parse_args (int argc, char **argv);

int
main (int argc, char **argv)
{
    g_agent.budget = AGENT_DEFAULT_BUDGET;
    g_agent.state = AGENT_IDLE;

    /* netfs_init FIRST (inference-translator order), then bootstrap */
    netfs_init ();

    for (int i = 0; i < NNODES; i++)
      {
        g_child_nn[i].name = node_names[i];
        g_child_nn[i].writable =
            (strcmp (node_names[i], "prompt") == 0
             || strcmp (node_names[i], "budget") == 0);
        g_children[i] = netfs_make_node (&g_child_nn[i]);
        g_child_nn[i].node = g_children[i];
      }
    g_root = netfs_make_node (&g_root_nn);
    netfs_root_node = g_root;
    g_root_nn.node = g_root;
    memset (&g_root->nn_stat, 0, sizeof g_root->nn_stat);
    g_root->nn_stat.st_mode = S_IFDIR | 0555;
    g_root->nn_stat.st_nlink = 2 + NNODES;
    g_root->nn_translated = S_IFDIR | 0555;

    /* Parse args inline (agent_parse_args would exit on --help) */
    for (int i = 1; i < argc; i++)
      {
        if (strcmp (argv[i], "--orchestrate") == 0 && i + 1 < argc)
            g_orchestrate = argv[++i];
        else if (strcmp (argv[i], "--db") == 0 && i + 1 < argc)
            g_db = argv[++i];
      }

    mach_port_t bootstrap;
    task_get_bootstrap_port (mach_task_self (), &bootstrap);
    if (bootstrap == MACH_PORT_NULL)
        error (1, 0, "Must be started as a translator (settrans -a /agent ...)");

    error_t err = netfs_startup (bootstrap, 0);
    if (err)
        error (3, err, "netfs_startup failed");
    netfs_server_loop ();
    return 0;
}

#endif /* ON_HURD */
