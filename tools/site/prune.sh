#!/usr/bin/env bash
{

# Deletes from the website what the build no longer makes (cmake/site.cmake
# runs it at every build of the site, before the links are checked):
#
#   tools/site/prune.sh <site directory> <list>
#
# The list names, one to a line and relative to the site, every file the
# build makes outside man/. Every other file outside man/ is deleted: the
# page of a Markdown file that was deleted or renamed, which would
# otherwise stay, be served, and be checked. man/ is tools/site/man.sh's,
# which deletes a build's old pages itself.

set -o errexit -o nounset -o pipefail

[ $# -eq 2 ] || { printf "usage: %s <site directory> <list>\n" "$0" >&2; exit 1; }
site=$1 list=$2

cd "$site"
find . -path ./man -prune -o -type f -print | while IFS= read -r file; do
    grep -q -x -F -- "${file#./}" "$list" || rm -- "./${file#./}"
done
find . -mindepth 1 -type d -empty -delete

exit
}
