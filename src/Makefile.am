# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org>

# On Hurd: the /agent netfs translator.  Elsewhere: the REPL binary
# (stdin/stdout driver, same protocol as the translator node files).
if ON_HURD
bin_PROGRAMS = agent-translator agent-translator-repl
agent_translator_SOURCES = agent-translator.c agent-hurd.c agent-core.c agent-core.h
agent_translator_CPPFLAGS = -DON_HURD -D_GNU_SOURCE
agent_translator_LDADD = -ltrivfs -lfshelp -lports -lihash -liohelp -lmachuser -lpthread -lshouldbeinlibc
else
bin_PROGRAMS = agent-translator-repl
endif

agent_translator_repl_SOURCES = agent-translator.c agent-repl.c agent-core.c agent-core.h
agent_translator_repl_LDADD = -lm -lpthread

noinst_HEADERS = agent-core.h
