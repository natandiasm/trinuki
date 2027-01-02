#!/usr/bin/env bash
# tests/run.sh: the menu's code that needs no phone, tried with plain Java. Needs a JDK 17+, and the Android platform that
# build.sh unpacks (JAR: another one). With names, only those: tests/run.sh SaveFilesTest
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd); JAR=${JAR:-$ROOT/work/plat/android-35/android.jar}
[ -f "$JAR" ] || { echo "no $JAR: run build.sh first, or give JAR=" >&2; exit 1; }
# Android's own org.json is only a stub in android.jar: a real one for the tests, never in the APK
JSON=$ROOT/work/dl/org.json.jar; mkdir -p "$ROOT/work/dl"
[ -f "$JSON" ] || { curl -fsSL --retry 8 -o "$JSON.part" https://repo1.maven.org/maven2/org/json/json/20240303/json-20240303.jar; mv "$JSON.part" "$JSON"; }
echo "3cf6cd6892e32e2b4c1c39e0f52f5248a2f5b37646fdfbb79a66b46b618414ed  $JSON" | sha256sum -c --quiet
export LC_ALL=C.UTF-8 # file names as on Android
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT
# the app against Android's classes alone, as build.sh does; the tests against the real org.json
javac -nowarn -Xlint:-options -encoding UTF-8 --release 11 -cp "$JAR" -d "$T/classes" "$ROOT"/stubs/fr/portnatif/sm3dl/*.java \
  "$ROOT"/java/fr/portnatif/ctrnative/*.java "$ROOT"/java/trinuki/menu/*.java
javac -nowarn -Xlint:-options -encoding UTF-8 --release 11 -cp "$T/classes:$JSON:$JAR" -d "$T/classes" "$ROOT"/tests/trinuki/menu/*.java
[ $# -gt 0 ] || set -- $(cd "$ROOT/tests/trinuki/menu" && ls *Test.java | sed 's/\.java$//')
for t; do java -ea -cp "$T/classes:$JSON:$JAR" "trinuki.menu.$t"; echo "$t ok"; done
