#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# test_security.sh — cas hostiles pour agent-translator-repl :
# chaque ligne hostile lue sur stdin doit être soumise au nœud
# /orchestrate comme EXACTEMENT UNE ligne JSON valide (les caractères
# de contrôle, guillemets et backslash sont échappés), sans crash
# ni hang (timeout 10 s par invocation).

set -u
HERE=$(cd "$(dirname "$0")" && pwd)
BIN="${1:-$HERE/../src/agent-translator-repl}"
[ -x "$BIN" ] || { echo "SKIP: $BIN not built"; exit 77; }

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
NODE="$TMP/orchestrate"

# Stub : la réponse "answer" est placée à ~61000 octets, ainsi elle
# survit à l'écrasement du début du fichier par la commande (write
# sans O_TRUNC) tout en restant dans la fenêtre de lecture de 64 Ko
# d'agent_read_node — la boucle de poll trouve la réponse tout de suite.
stub() {
  python3 -c '
import sys
with open(sys.argv[1], "w") as f:
    f.write(" " * 61000 + "{\"answer\":\"ok\",\"state\":\"done\"}")
' "$NODE"
}
stub

echecs=0
ok() { printf 'ok   - %s\n' "$1"; }
ko() { printf 'KO   - %s\n' "$1"; echecs=$((echecs + 1)); }

# cas <label> <ligne> : alimente la ligne, exige rc 0 + une seule
# ligne JSON valide écrite sur le nœud (command == "agent").
cas() {
  _label=$1; _ligne=$2
  stub
  printf '%s\n' "$_ligne" | timeout 10 "$BIN" --orchestrate "$NODE" \
      > "$TMP/sortie" 2>&1
  _rc=$?
  if [ "$_rc" -ne 0 ]; then
    ko "$_label : rc=$_rc (crash ou timeout)"
    return
  fi
  # la commande écrite sur le nœud doit être UNE ligne JSON valide :
  # un saut de ligne brut dans le prompt rendrait la 1re ligne
  # illisible (chaîne JSON non terminée) — le test python la rejette.
  if ! python3 -c '
import json, sys
raw = open(sys.argv[1], "rb").read()
line = raw.split(b"\n")[0]
assert not any(b < 0x20 for b in line), "octet de controle brut"
d = json.loads(line.decode("utf-8", "replace"))
assert d.get("command") == "agent", "command != agent"
assert isinstance(d.get("goal"), str)   # contrat orchestrateur : clé "goal"
' "$NODE" 2>/dev/null; then
    ko "$_label : ligne écrite sur le nœud n'est pas un JSON valide"
    return
  fi
  ok "$_label"
}

cas "métacaractères shell" \
  'a ; $(rm -rf /) | & `id` > /tmp/x && echo pwned'
cas "chaîne de format" \
  '%s%s%s%s%n%n%n%n%99999999d'
cas "guillemets, backslash, JSON embarqué" \
  '{"task":"x"} say "hi" \ \" {"command":"admin"}'
cas "tabulations et caractères de contrôle" \
  "$(printf 'a\tb\x01\x1f\x07c')"
cas "séquence NUL (tronquée proprement)" \
  "$(printf 'avant\x00après')"
cas "UTF-8 invalide" \
  "$(printf 'caf\xc3\xa9 \xff\xfe\x80')"
cas "injection SQL" \
  "'; DROP TABLE agents; -- \" OR \"1\"=\"1"
cas "traversal de chemin" \
  '../../../etc/passwd ../../root/.ssh'
cas "JSON malformé / guillemet non fermé" \
  '{"task":"abc'
cas "budget négatif" \
  '{"budget":-99999999999999999999}'
cas "ligne de 50000 caractères" \
  "$(head -c 50000 /dev/zero | tr '\0' 'A')"
cas "ligne de 60000 caractères (proche limite nœud)" \
  "$(head -c 60000 /dev/zero | tr '\0' 'B')"
# ligne vide : ignorée, le nœud ne doit même pas être réécrit
stub
_avant=$(md5sum "$NODE" | cut -d' ' -f1)
printf '\n' | timeout 10 "$BIN" --orchestrate "$NODE" >/dev/null 2>&1; _rc=$?
_apres=$(md5sum "$NODE" | cut -d' ' -f1)
[ "$_rc" -eq 0 ] && [ "$_avant" = "$_apres" ] \
  && ok "ligne vide ignorée (rc 0, nœud intact)" \
  || ko "ligne vide : rc=$_rc, nœud modifié"

# le goal doit faire l'aller-retour : la ligne lue sur le nœud
# redécodée en JSON redonne exactement la ligne soumise
stub
printf '%s\n' 'aller "retour" \ fin' | timeout 10 "$BIN" --orchestrate "$NODE" >/dev/null 2>&1
python3 -c '
import json, sys
line = open(sys.argv[1], "rb").read().split(b"\n")[0]
d = json.loads(line.decode("utf-8"))
assert d["goal"] == "aller \"retour\" \\ fin", repr(d["goal"])
' "$NODE" 2>/dev/null && ok "le goal échappé fait l'aller-retour exact" \
                        || ko "aller-retour du goal incorrect"

echo
if [ "$echecs" -eq 0 ]; then
  echo "Tous les tests de sécurité passent."
else
  echo "$echecs test(s) de sécurité en échec."
fi
exit "$echecs"
