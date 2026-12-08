#!/bin/bash
# Checks that a change to HostSupport's virtual functions also updates the Python bindings.
#
# The adapters in HostSupport/python/src override HostSupport's virtual functions and mark each
# override with `override`, so a changed or removed signature already breaks their build. A new
# virtual function with a default body doesn't: the adapter silently inherits it, and Python can't
# override it. So a change that adds, removes or changes a virtual function declaration in
# HostSupport/include must also change HostSupport/python/src, or give the reason in a
# "Bindings:" line of the pull request description (e.g. "Bindings: not needed, a GUI hook").
# Not seen: removing an #ifdef that makes an existing virtual function visible (rare); what follows
# a `{` inside a declaration (a `= {}` default argument: the declaration is cut there); a `//` in a
# string default argument (the rest of its line is taken for a comment); the second of two
# declarations on one line; a virtual function moved to another class of the same header (the
# declarations have no class name). False positives: a `#define ... virtual`, and virtual
# inheritance (`class B : public virtual A`). None is in HostSupport/include now.
# Its self-test: check-bindings-sync-test.sh, next to it.
#
# Usage: check-bindings-sync.sh BASE [HEAD]  (default HEAD: HEAD)
# Environment: PR_BODY, the pull request description (may be empty).
set -euo pipefail

base=${1:?usage: $0 BASE [HEAD]}
head=${2:-HEAD}

# The virtual function declarations of the header on stdin, sorted, one per line: from `virtual`
# to the first `;` or `{`, joined over its lines (a parameter may be on a line of its own),
# without comments, and with whitespace changes ignored (as `git diff -w` did).
declarations() {
  awk '
    {
      line = $0; out = ""
      # drop the comments (a /* */ comment may span lines)
      while (line != "") {
        if (incomment) {
          i = index(line, "*/")
          if (i == 0) break
          line = substr(line, i + 2); incomment = 0
        } else {
          i = index(line, "/*"); j = index(line, "//")
          if (j > 0 && (i == 0 || j < i)) { out = out substr(line, 1, j - 1); break }
          if (i == 0) { out = out line; break }
          out = out substr(line, 1, i - 1) " "; line = substr(line, i + 2); incomment = 1
        }
      }
      if (decl == "") {
        k = match(out, /(^|[^A-Za-z0-9_])virtual([^A-Za-z0-9_]|$)/)
        if (k == 0) next
        out = substr(out, k)
      }
      decl = decl " " out
      if (decl ~ /[;{]/) {
        sub(/[;{].*$/, "", decl)
        gsub(/[[:space:]]+/, " ", decl)
        print decl; decl = ""
      }
    }' | sed -E -e 's/ ?([][(){},*&<>=:]) ?/\1/g' -e 's/^ //' -e 's/ $//' | LC_ALL=C sort
}

# the declarations of file $2 at revision $1 (none if it doesn't exist there)
declarations_at() {
  if git cat-file -e "$1:$2" 2>/dev/null; then
    git show "$1:$2" | declarations
  fi
}

# the removed (-) and added (+) declarations, file by file (the diff runs on its own, so a bad ref
# fails the check; a declaration that only moves within its file is unchanged)
files=$(git diff --name-only "$base" "$head" -- HostSupport/include)
changed=""
while IFS= read -r f; do
  [ -n "$f" ] || continue
  d=$(LC_ALL=C comm -3 <(declarations_at "$base" "$f") <(declarations_at "$head" "$f") \
    | awk '{ if (sub(/^\t/, "")) print "+" $0; else print "-" $0 }')
  if [ -n "$d" ]; then
    changed+="$f:"$'\n'"$d"$'\n'
  fi
done <<< "$files"
if [ -z "$changed" ]; then
  echo "No virtual function of HostSupport/include changed."
  exit 0
fi
echo "Virtual functions changed in HostSupport/include:"
printf '%s' "$changed"

bindings=$(git diff --name-only "$base" "$head" -- HostSupport/python/src)
if [ -n "$bindings" ]; then
  echo "HostSupport/python/src changes too: the reviewers check that it matches."
  exit 0
fi
# a "Bindings:" line with a reason (optionally bold or a list item)
reason=$(printf '%s\n' "${PR_BODY:-}" | tr -d '\r' \
  | grep -E '^[[:space:]*_-]*Bindings:[[:space:]*_]*[^[:space:]*_]' | head -1 || true)
if [ -n "$reason" ]; then
  echo "The bindings are unchanged; the description says why: $reason"
  exit 0
fi
echo "::error::HostSupport's virtual functions changed, but the Python bindings (HostSupport/python/src) didn't." \
  "Update the adapters, or add a line \"Bindings: <why they don't need to change>\" to the pull request description."
exit 1
