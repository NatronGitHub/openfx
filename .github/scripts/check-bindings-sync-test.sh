#!/bin/bash
# Self-test of check-bindings-sync.sh: runs it on the commits of a scratch git repository, each
# changing a header of HostSupport/include, and checks its exit status (1: the bindings must
# change). Run by .github/workflows/bindings-sync.yml, before the check itself.
#
# Usage: check-bindings-sync-test.sh
set -euo pipefail
unset PR_BODY

check="$(cd "$(dirname "$0")" && pwd)/check-bindings-sync.sh"
repo=$(mktemp -d "${TMPDIR:-/tmp}/check-bindings-sync-test.XXXXXX")
trap 'rm -rf "$repo"' EXIT
cd "$repo"
git init -q
git config user.name test
git config user.email test@example.invalid
git config commit.gpgsign false
mkdir -p HostSupport/include HostSupport/python/src
h=HostSupport/include/ofxhTest.h
cat > "$h" <<'EOF'
class Instance {
public:
  // a comment that says virtual
  virtual int render(double time,
                     int view) = 0;
  virtual void hook() {}
  int notVirtual(int a);
  /* a block comment that has a declaration:
     virtual void commented(); */
  virtual int transform(double time,
#ifdef OFX_EXTENSIONS_NATRON
                        int* edges = nullptr,
#endif
                        int view = 0) override;
};
EOF
echo "// adapter" > HostSupport/python/src/adapter.cpp
git add -A && git commit -q -m base

failures=0
# edit PERL-EXPRESSION: edits the header in place
edit() {
  perl -pi -e "$1" "$h"
}
# expect STATUS DESCRIPTION [PR_BODY]: commits the working tree, runs the check on the commit,
# then goes back to the base
expect() {
  git add -A && git commit -q -m "$2"  # (fails if the edit changed nothing)
  local status=0
  PR_BODY=${3:-} "$check" HEAD^ HEAD > out.log 2>&1 || status=$?
  if [ "$status" = "$1" ]; then
    echo "ok: $2 (exit $status)"
  else
    echo "FAILED: $2: exit $status, expected $1"
    sed 's/^/    /' out.log
    failures=$((failures + 1))
  fi
  rm -f out.log
  git reset -q --hard HEAD^
}

# a parameter added on a continuation line, which has no `virtual` (#498)
edit 's/int view\) = 0;/int view, int edges) = 0;/'
expect 1 "parameter added on a continuation line"
edit 's/int view\) = 0;/int view, int edges) = 0;/'
expect 0 "the same, with a Bindings: line" "Bindings: not needed, a test"
edit 's/int view\) = 0;/int view, int edges) = 0;/'
echo "// changed" >> HostSupport/python/src/adapter.cpp
expect 0 "the same, with the bindings changed"
edit 's/^(  virtual void hook\(\) \{\})$/$1\n  virtual void newHook() {}/'
expect 1 "a virtual function added"
edit '$_ = "" if /virtual void hook/'
expect 1 "a virtual function removed"
edit 's/^ +int view/      int   view/'
expect 0 "the declaration reindented"
edit 's/a comment that says virtual/virtual, the comment changed/'
expect 0 "a comment that says virtual changed"
edit 's/int notVirtual\(int a\);/int notVirtual(int a, int b);/'
expect 0 "a non-virtual function changed"
# the shapes of the real headers: an #ifdef in a parameter list (the #495 case), default arguments,
# override, a /* */ comment over several lines
edit 's/^( +int\* edges = nullptr,)$/$1\n                        int* more = nullptr,/'
expect 1 "a parameter added in an #ifdef of a parameter list"
edit 's/int view = 0\) override;/int view = 1) override;/'
expect 1 "a default argument changed"
edit 's/\) override;/);/'
expect 1 "override removed"
edit 's/virtual void commented\(\);/virtual void commented(int);/'
expect 0 "a declaration in a /* */ comment changed"

if [ "$failures" -ne 0 ]; then
  echo "::error::check-bindings-sync-test.sh: $failures case(s) failed"
  exit 1
fi
echo "check-bindings-sync.sh: all cases passed"
