/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org> */

/* agent-core.c — the holistic bridge: /agent prompt → /orchestrate
 * agent command → poll → /agent/response + /agent/trace.
 *
 * The agent node never talks to /llm or /db directly: everything goes
 * through the orchestrator, which owns the fleet, the storage and the
 * tool execution.  This keeps the trust boundary in one place.
 */

#ifndef _GNU_SOURCE
# define _GNU_SOURCE 1
#endif

#include "agent-core.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

struct agent_session g_agent;
const char *g_orchestrate = "/orchestrate";
const char *g_db = "/db";

/* Borne d'attente d'ouverture/lecture/écriture d'un nœud : un FIFO
 * sans lecteur/écrivain ne doit jamais bloquer indéfiniment. */
#define AGENT_NODE_TIMEOUT_MS 10000

/* Attend que FD soit prêt pour EVENTS, avec timeout borné.
 * Retourne 0 si prêt, -1 sinon (errno = ETIMEDOUT au timeout). */
static int
attend (int fd, short events)
{
    struct pollfd p;
    int r;
    p.fd = fd;
    p.events = events;
    p.revents = 0;
    do
        r = poll (&p, 1, AGENT_NODE_TIMEOUT_MS);
    while (r < 0 && errno == EINTR);
    if (r <= 0)
      {
        if (r == 0)
            errno = ETIMEDOUT;
        return -1;
      }
    return 0;
}

/* Tool allowlist forwarded to the orchestrator (subset of
 * orchestrator agent.c agent_tools[]). */
static const char *const agent_tools[] = {
    "node_read", "node_write", "db_select", "db_insert",
    "web_get", "status", "metrics", "history", "replay", "watch"
};
#define NTOOLS ((int) (sizeof agent_tools / sizeof agent_tools[0]))

long
agent_read_node (const char *path, char *buf, size_t cap)
{
    if (cap == 0)
      return -1;
    /* O_NONBLOCK : ouvrir un FIFO en lecture sans écrivain ne bloque
     * pas ; l'attente est bornée par poll() ci-dessous. */
    int fd = open (path, O_RDONLY | O_NONBLOCK);
    if (fd < 0)
        return -1;
    if (attend (fd, POLLIN) < 0)
      {
        int e = errno;
        close (fd);
        errno = e;
        return -1;
      }
    ssize_t r = -1;
    for (;;)
      {
        r = read (fd, buf, cap - 1);
        if (r >= 0)
            break;
        if (errno != EAGAIN && errno != EWOULDBLOCK)
            break;
        if (attend (fd, POLLIN) < 0)   /* EAGAIN : réattendre, borné */
          {
            int e = errno;
            close (fd);
            errno = e;
            return -1;
          }
      }
    close (fd);
    if (r < 0)
        return -1;
    buf[r] = '\0';
    return r;
}

int
agent_write_node (const char *path, const char *data, size_t len)
{
    /* O_NONBLOCK : un FIFO sans lecteur rend l'open non bloquant
     * (ENXIO) au lieu d'attendre indéfiniment. */
    int fd = open (path, O_WRONLY | O_NONBLOCK);
    if (fd < 0)
        return -1;
    if (attend (fd, POLLOUT) < 0)
      {
        int e = errno;
        close (fd);
        errno = e;
        return -1;
      }
    size_t fait = 0;
    while (fait < len)
      {
        ssize_t w = write (fd, data + fait, len - fait);
        if (w < 0)
          {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
              {
                if (attend (fd, POLLOUT) < 0)
                  {
                    int e = errno;
                    close (fd);
                    errno = e;
                    return -1;
                  }
                continue;
              }
            int e = errno;
            close (fd);
            errno = e;
            return -1;
          }
        fait += (size_t) w;
      }
    close (fd);
    return 0;
}

/* Append SRC to DST at offset O without ever exceeding CAP-1 (NUL
 * always written); returns the new offset.  Shared bounded-append
 * helper for every manual buffer assembly in this file. */
size_t
agent_append (char *dst, size_t cap, size_t o, const char *src)
{
    if (cap == 0)
        return 0;
    if (o >= cap - 1)
      {
        dst[cap - 1] = '\0';
        return cap - 1;
      }
    size_t l = strlen (src);
    if (l > cap - 1 - o)
        l = cap - 1 - o;
    memcpy (dst + o, src, l);
    o += l;
    dst[o] = '\0';
    return o;
}

/* Build the orchestrator agent command line for a task. */
static void
build_agent_cmd (char *out, size_t cap, const char *prompt)
{
    /* Escape double quotes, backslashes and control characters in the
     * prompt for JSON, so the command always stays ONE JSON line
     * (a raw newline/tab would break the orchestrator contract). */
    char esc[AGENT_MAX_LINE * 2];
    size_t o = 0;
    esc[0] = '\0';
    for (const char *p = prompt; *p != '\0'; p++)
      {
        unsigned char c = (unsigned char) *p;
        char e[8];
        if (c == '"' || c == '\\')
          {
            e[0] = '\\';
            e[1] = (char) c;
            e[2] = '\0';
          }
        else if (c < 0x20)
            snprintf (e, sizeof e, "\\u%04x", c);
        else
          {
            e[0] = (char) c;
            e[1] = '\0';
          }
        size_t elen = strlen (e);
        if (o + elen >= sizeof esc - 1)
            break;               /* would truncate the escape: stop */
        o = agent_append (esc, sizeof esc, o, e);
      }
    /* The orchestrator agent contract uses the "goal" key (same frozen
     * contract as the agent-translator CLI, SPEC §5) — not "prompt". */
    snprintf (out, cap,
              "{\"command\":\"agent\",\"goal\":\"%s\",\"budget\":%lld,"
              "\"tools\":[\"db_select\",\"db_insert\",\"node_read\",\"status\","
              "\"metrics\",\"history\",\"web_get\"]}",
              esc, g_agent.budget);
}

int
agent_submit (const char *prompt)
{
    /* Preserve the budget possibly set via {"budget":N}: the memset
     * below wipes g_agent, so read it first (otherwise it would
     * always fall back to AGENT_DEFAULT_BUDGET). */
    long long budget = g_agent.budget;
    memset (&g_agent, 0, sizeof g_agent);
    g_agent.state = AGENT_RUNNING;
    g_agent.budget = budget > 0 ? budget : AGENT_DEFAULT_BUDGET;
    snprintf (g_agent.prompt, sizeof g_agent.prompt, "%s", prompt);

    char cmd[AGENT_MAX_LINE * 2 + 512];
    build_agent_cmd (cmd, sizeof cmd, prompt);
    size_t cl = strlen (cmd);
    if (cl + 1 >= sizeof cmd)
        cl = sizeof cmd - 2;
    cmd[cl++] = '\n';

    /* Write the command to /orchestrate */
    if (agent_write_node (g_orchestrate, cmd, cl) != 0)
      {
        g_agent.state = AGENT_ERROR;
        snprintf (g_agent.error, sizeof g_agent.error,
                  "cannot write %s: %s", g_orchestrate, strerror (errno));
        return -1;
      }

    /* Poll the orchestrator until the run finishes (state != running).
     * Borne temporelle réelle (~5 min) : chaque lecture peut
     * attendre jusqu'à AGENT_NODE_TIMEOUT_MS, donc le compteur
     * d'itérations seul ne bornerait plus la durée totale. */
    char prev[AGENT_MAX_LINE] = "";
    struct timespec t0;
    clock_gettime (CLOCK_MONOTONIC, &t0);
    for (int poll = 0; poll < 600; poll++)   /* up to ~5 min */
      {
        struct timespec now;
        clock_gettime (CLOCK_MONOTONIC, &now);
        if (now.tv_sec - t0.tv_sec >= 300)
            break;
        char resp[AGENT_MAX_LINE];
        long n = agent_read_node (g_orchestrate, resp, sizeof resp);
        if (n > 0)
          {
            /* Look for the agent answer in the response */
            if (strstr (resp, "\"answer\"") != NULL
                || strstr (resp, "\"state\":\"done\"") != NULL
                || strstr (resp, "\"state\": \"done\"") != NULL)
              {
                snprintf (g_agent.response, sizeof g_agent.response,
                          "%.*s", (int) (n < (long) sizeof g_agent.response - 1
                                          ? n : (long) sizeof g_agent.response - 1),
                          resp);
                /* Save one trace line */
                if (g_agent.ntrace < AGENT_MAX_TRACE)
                  snprintf (g_agent.trace[g_agent.ntrace++],
                            AGENT_MAX_LINE, "%s", resp);
                g_agent.state = AGENT_DONE;
                g_agent.turn++;
                return 0;
              }
            if (strstr (resp, "\"error\"") != NULL)
              {
                g_agent.state = AGENT_ERROR;
                snprintf (g_agent.error, sizeof g_agent.error, "%s", resp);
                return -1;
              }
            /* Still running — save as trace if changed */
            if (strcmp (prev, resp) != 0 && g_agent.ntrace < AGENT_MAX_TRACE)
              {
                snprintf (g_agent.trace[g_agent.ntrace++], AGENT_MAX_LINE,
                          "%s", resp);
                snprintf (prev, sizeof prev, "%s", resp);
                /* Extract turn number if present */
                const char *t = strstr (resp, "\"turn\"");
                if (t != NULL)
                  {
                    /* bounded parse: atoi(t+7) assumed `":N` and could
                       read past the match on a truncated response */
                    int turn;
                    if (sscanf (t + 6, ": %d", &turn) == 1)
                        g_agent.turn = turn;
                  }
              }
          }
        usleep (500000);   /* 500 ms */
      }

    /* Timeout — mark as done with whatever we have */
    g_agent.state = AGENT_DONE;
    return 0;
}

void
agent_status_json (char *out, size_t cap)
{
    static const char *states[] = { "idle", "running", "done", "error" };
    snprintf (out, cap,
              "{\"state\":\"%s\",\"turn\":%d,\"budget\":%lld,"
              "\"trace_lines\":%d,\"orchestrate\":\"%s\",\"db\":\"%s\"}",
              states[g_agent.state], g_agent.turn, g_agent.budget,
              g_agent.ntrace, g_orchestrate, g_db);
}

void
agent_tools_json (char *out, size_t cap)
{
    if (cap == 0)
        return;
    size_t o = 0;
    int w = snprintf (out, cap, "[");
    if (w < 0)
      { out[0] = '\0'; return; }
    /* clamp : snprintf renvoie la longueur qu'il aurait fallu écrire,
     * ne jamais dépasser cap (sinon cap - o déborde en size_t). */
    o = (size_t) w < cap ? (size_t) w : cap - 1;
    for (int i = 0; i < NTOOLS && o + 4 < cap; i++)
      {
        w = snprintf (out + o, cap - o, "%s\"%s\"",
                      i > 0 ? "," : "", agent_tools[i]);
        if (w < 0)
            break;
        o += (size_t) w;
        if (o >= cap)
          { o = cap - 1; break; }
      }
    snprintf (out + o, cap - o, "]");
}

size_t
agent_trace_ndjson (char *out, size_t cap)
{
    size_t o = 0;
    for (int i = 0; i < g_agent.ntrace; i++)
      {
        size_t avant = o;
        o = agent_append (out, cap, o, g_agent.trace[i]);
        if (o == avant)
            break;              /* plus de place */
        o = agent_append (out, cap, o, "\n");
      }
    return o;
}
