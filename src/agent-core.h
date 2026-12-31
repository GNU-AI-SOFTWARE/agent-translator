/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org> */

/* agent-core.h — shared core of the /agent translator: the holistic
 * bridge between a user prompt and the orchestrator's agent loop.
 *
 * The /agent node exposes a small directory of files:
 *   prompt    write a JSON task here → starts a session on /orchestrate
 *   status    current session state (idle/running/done/error + turn)
 *   response  final answer of the last session
 *   trace     one JSON line per turn
 *   tools     the tool allowlist forwarded to the orchestrator
 *   budget    compute budget in bytes (read/write)
 *
 * All orchestrator interaction goes through ONE function:
 *   agent_submit()  — writes {"command":"agent",...} to /orchestrate,
 *                     polls until the run finishes, collects the trace.
 */

#ifndef AGENT_CORE_H
#define AGENT_CORE_H

#include <stddef.h>
#include <stdbool.h>

#define AGENT_MAX_LINE    65536
#define AGENT_MAX_TRACE   256
#define AGENT_DEFAULT_BUDGET (1024LL * 1024)   /* 1 MiB, same as orchestrator */

/* Session state machine */
typedef enum {
    AGENT_IDLE = 0,
    AGENT_RUNNING,
    AGENT_DONE,
    AGENT_ERROR
} agent_state_t;

struct agent_session {
    agent_state_t state;
    int turn;                       /* current turn number */
    long long budget;              /* compute budget in bytes */
    char prompt[AGENT_MAX_LINE];    /* last submitted task */
    char response[AGENT_MAX_LINE];  /* final answer */
    char trace[AGENT_MAX_TRACE][AGENT_MAX_LINE]; /* per-turn trace */
    int ntrace;
    char error[512];
};

/* Global session state (single-threaded command path). */
extern struct agent_session g_agent;

/* Paths of the nodes we talk to (set from argv/env). */
extern const char *g_orchestrate;   /* default /orchestrate */
extern const char *g_db;            /* default /db */

/* Submit PROMPT (a JSON task line) to the orchestrator agent loop.
 * Blocks until the run finishes or the budget is exhausted.
 * Returns 0 on success, -1 on transport error.  Fills g_agent. */
int agent_submit (const char *prompt);

/* Read a small file node (whole content into buf). */
long agent_read_node (const char *path, char *buf, size_t cap);

/* Write one line to a node. */
int agent_write_node (const char *path, const char *data, size_t len);

/* Current state as a JSON line. */
void agent_status_json (char *out, size_t cap);

/* Tools allowlist as a JSON array line. */
void agent_tools_json (char *out, size_t cap);

/* Trace as NDJSON (one JSON per line). */
size_t agent_trace_ndjson (char *out, size_t cap);

/* Bounded-append helper: appends SRC to DST at offset O without ever
 * exceeding CAP-1 (NUL always written); returns the new offset. */
size_t agent_append (char *dst, size_t cap, size_t o, const char *src);

#endif /* AGENT_CORE_H */
