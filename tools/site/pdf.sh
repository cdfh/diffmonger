#!/usr/bin/env bash
{

# Compiles a LaTeX document as a PDF for the website (cmake/site.cmake runs
# it):
#
#   tools/site/pdf.sh <document.tex> <work directory> <file.pdf>
#
# pdflatex runs in the work directory, which keeps what it writes there
# (the .aux, the .log) from one build to the next, as often as the
# cross-references take to settle: until a run leaves the .aux as it found
# it. Silent, unless a run fails or the references do not settle: then it
# fails, printing the end of the log.

set -o errexit -o nounset -o pipefail

die() { printf "%s: %s\n" "$0" "$*" >&2; exit 1; }

[ $# -eq 3 ] || die "usage: $0 <document.tex> <work directory> <file.pdf>"
document=$1 work=$2 pdf=$3

name=$(basename "$document" .tex)
mkdir -p "$work" "$(dirname "$pdf")"

settled=false
for _ in 1 2 3 4 5; do
    before=$(cksum "$work/$name.aux" 2>/dev/null || true)
    pdflatex -halt-on-error -interaction=batchmode -output-directory="$work" "$document" > /dev/null || {
        tail -n 30 "$work/$name.log" >&2
        die "$document does not compile"
    }
    if [ "$before" = "$(cksum "$work/$name.aux")" ]; then
        settled=true
        break
    fi
done
$settled || { tail -n 30 "$work/$name.log" >&2; die "the cross-references of $document do not settle"; }

cp "$work/$name.pdf" "$pdf"

exit
}
