#!/usr/bin/env bash
{

# Rebuilds the website whenever one of its sources changes (the build's
# target site-watch runs it; cmake/site.cmake):
#
#   tools/site/watch.sh <source directory> <build directory> <directory of pages>
#
# Watched: README.md, the pages and their figures, and tools/site/. A
# build that fails is reported, and the watch goes on. entr leaves when a
# file is added to a directory it watches (-d) or a file it watches is
# deleted, and is started again with the new list; interrupted (Ctrl-C), it
# leaves with status 0, which ends the watch. It needs a terminal.

set -o nounset -o pipefail

[ $# -eq 3 ] || { printf "usage: %s <source directory> <build directory> <directory of pages>\n" "$0" >&2; exit 1; }
source=$1 build=$2 pages=$3

cd "$source" || exit 1
while
    { echo README.md; find "$pages" tools/site -type f; } \
        | entr -d cmake --build "$build" --target site
    [ $? -ne 0 ] && [ -t 0 ]
do sleep 1; done

exit 0
}
