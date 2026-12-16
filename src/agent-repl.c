/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org> */

/* agent-repl.c — non-Hurd main: stdin/stdout driver with the same
 * protocol as the /agent node files.  Reads one JSON task per line
 * from stdin, submits it to the orchestrator, prints the response.
 *
 *   echo '{"task":"..."}' | agent-translator-repl --orchestrate /orchestrate
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include "agent-core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int agent_parse_args (int argc, char **argv);

int
main (int argc, char **argv)
{
    agent_parse_args (argc, argv);
    g_agent.budget = AGENT_DEFAULT_BUDGET;

    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline (&line, &cap, stdin)) >= 0)
      {
        if (n > 0 && line[n - 1] == '\n')
            line[--n] = '\0';
        if (n == 0)
            continue;
        printf ("→ submit: %s\n", line);
        if (agent_submit (line) == 0)
          {
            char st[1024];
            agent_status_json (st, sizeof st);
            printf ("  status: %s\n", st);
            printf ("  response: %s\n", g_agent.response);
            char tr[AGENT_MAX_LINE];
            size_t tl = agent_trace_ndjson (tr, sizeof tr);
            if (tl > 0)
                printf ("  trace (%zu bytes):\n%s", tl, tr);
          }
        else
          {
            printf ("  error: %s\n", g_agent.error);
          }
        fflush (stdout);
      }
    free (line);
    return 0;
}
