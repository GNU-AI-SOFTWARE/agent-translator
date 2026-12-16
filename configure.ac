# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org>

# agent-translator — /agent, the holistic agent node of the GNU AI stack.
#
# Mount on Hurd:
#   settrans -a /agent agent-translator --orchestrate /orchestrate --db /db
#
# Then:
#   echo '{"task":"ecris une fonction python qui somme une liste"}' > /agent/prompt
#   cat /agent/status     → {"state":"running","turn":3,...}
#   cat /agent/response   → the final answer JSON
#   cat /agent/trace      → full turn-by-turn trace
#   cat /agent/tools      → allowlist of agent tools
#
# Sub-nodes:
#   prompt    (rw)  write a JSON task here to start an agent session
#   status    (r)   {"state":"idle|running|done|error", ...}
#   response  (r)   final answer of the last session
#   trace     (r)   full trace (one JSON per turn)
#   tools     (r)   available tool allowlist
#   budget    (rw)  read/write the compute budget in bytes
#   help      (r)   usage

AC_INIT([agent-translator], m4_esyscmd([cat VERSION | tr -d ' \n']), [claire@gnu-ai.org])
AC_CONFIG_SRCDIR([src/agent-translator.c])
AM_INIT_AUTOMAKE([-Wall -Werror foreign subdir-objects])

AC_CANONICAL_HOST
AC_USE_SYSTEM_EXTENSIONS
AC_PROG_CC
AM_PROG_AR
AC_PROG_RANLIB

case "$host_os" in
  gnu*|mach*) hurd_system=yes ;;
  *)          hurd_system=no ;;
esac
AM_CONDITIONAL([ON_HURD], [test "x$hurd_system" = xyes])

AC_CONFIG_HEADERS([config.h])
AC_CONFIG_FILES([Makefile src/Makefile tests/Makefile])
AC_OUTPUT
