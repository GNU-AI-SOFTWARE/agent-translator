/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org> */

/* agent-translator.c — shared entry: argument parsing + version/help.
 * The Hurd main lives in agent-hurd.c, the REPL main in agent-repl.c.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include "agent-core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef VERSION
# define VERSION "0.1.0"
#endif

static void
usage (FILE *f, const char *prog)
{
    fprintf (f,
        "Usage: %s [OPTIONS]\n"
        "Holistic /agent node — bridges user prompts to the orchestrator.\n"
        "\n"
        "  --orchestrate PATH   /orchestrate node (default /orchestrate)\n"
        "  --db PATH           /db node (default /db)\n"
        "  -V, --version       print version\n"
        "  -h, --help          this help\n"
        "\n"
        "On Hurd: settrans -a /agent agent-translator --orchestrate /orchestrate\n",
        prog);
}

int
agent_parse_args (int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
      {
        if (strcmp (argv[i], "--orchestrate") == 0 && i + 1 < argc)
            g_orchestrate = argv[++i];
        else if (strcmp (argv[i], "--db") == 0 && i + 1 < argc)
            g_db = argv[++i];
        else if (strcmp (argv[i], "-V") == 0
                 || strcmp (argv[i], "--version") == 0)
          {
            printf ("agent-translator (GNU AI) %s — GPLv3+\n", VERSION);
            exit (0);
          }
        else if (strcmp (argv[i], "-h") == 0
                 || strcmp (argv[i], "--help") == 0)
          {
            usage (stdout, argv[0]);
            exit (0);
          }
      }
    return 0;
}
