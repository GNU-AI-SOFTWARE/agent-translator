<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# agent-translator — the `/agent` holistic node

A GNU/Hurd translator mounted at `/agent` that bridges user prompts to the
orchestrator's agent loop — one place to talk to the whole stack.

## Mount

```sh
settrans -a /agent agent-translator --orchestrate /orchestrate --db /db
```

## Use

```sh
echo '{"task":"ecris une fonction python qui somme une liste"}' > /agent/prompt
cat /agent/status     # {"state":"running","turn":3,...}
cat /agent/response   # final answer JSON from the orchestrator
cat /agent/trace      # one JSON line per agent turn
cat /agent/tools      # tool allowlist
cat /agent/budget     # compute budget in bytes
echo 2097152 > /agent/budget
```

## Architecture

```
user → /agent/prompt → /orchestrate (agent loop) → /llm1..N + /db + /web
              ↓                                              ↓
        /agent/status ←──── poll /orchestrate ──────────────┘
        /agent/response
        /agent/trace
```

The `/agent` node never touches `/llm` or `/db` directly — the orchestrator
owns the fleet, storage, and tool execution. Single trust boundary.
