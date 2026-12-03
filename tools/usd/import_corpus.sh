#!/bin/bash
# Loading test over the local USD samples: opens each file with import_check (the importer, no viewer) and records the exit code, the time and
# the first report line. Output (not tracked): out/usd/corpus/import_results.tsv
# usage: tools/usd/import_corpus.sh [file-list]   (default list: out/usd/corpus/import_files.txt)
cd "$(dirname "$0")/../.." || exit 1
list=${1:-out/usd/corpus/import_files.txt}
result=${IMPORT_RESULT:-out/usd/corpus/import_results.tsv}
export PATH="$PWD/vcpkg_installed/x64-windows/bin:$PATH"
printf 'exit\tseconds\tfile\tfirst report line\tOpenUSD warnings\n' > "$result"
while read -r f; do
  [ -z "$f" ] && continue
  start=$(date +%s)
  out=$(timeout "${IMPORT_TIMEOUT:-600}" out/usd-spike/import_check.exe "$f" 2>&1); rc=$?
  secs=$(( $(date +%s) - start ))
  first=$(printf '%s\n' "$out" | grep -m1 -e '^report: USD:' -e '^import failed' | cut -c1-220)
  [ -z "$first" ] && first=$(printf '%s\n' "$out" | grep -m1 -e 'rror' | cut -c1-220)
  warns=$(printf '%s\n' "$out" | grep -c '^Warning')
  printf '%s\t%s\t%s\t%s\t%s\n' "$rc" "$secs" "$f" "$first" "$warns" >> "$result"
done < "$list"
echo DONE >> "$result"
