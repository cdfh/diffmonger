#!/usr/bin/env bash
{

# Renders one build's man pages as HTML for the website (cmake/site.cmake
# runs it; design.md §4.14, {concept:roff-pages}):
#
#   tools/site/man.sh <man1 directory> <program> <output directory>
#
# Every <program>*.1 of the first, as the build wrote it and installs it,
# becomes <name>.html in the last, through mandoc. In the build's own page
# (diffmonger-zfs.html) each command listed links to the command's page,
# and the foot of every page links back to the build's page. Fails if
# mandoc finds an error in a page or the build's page lists no command; a
# command with no page is a dead link, which tools/site/check-links.sh
# finds.

set -o errexit -o nounset -o pipefail

die() { printf "%s: %s\n" "$0" "$*" >&2; exit 1; }

[ $# -eq 3 ] || die "usage: $0 <man1 directory> <program> <output directory>"
man=$1 program=$2 out=$3

mkdir -p "$out"
rm -f "${out:?}/${program:?}.html" "${out:?}/${program:?}"-*.html

# -W error: a page that mandoc cannot render as written fails; its
# warnings do not (the pages give no date, which mandoc warns of).
for page in "$man/$program.1" "$man/$program"-*.1; do
    name=$(basename "$page" .1)
    mandoc -man -Thtml -W error -Ostyle=../site.css "$page" > "$out/$name.html.new" \
        || die "mandoc failed on $name.1"
    # The foot names the build (.TH's source): a link back to its page.
    sed -i "s|<td class=\"foot-os\">$program</td>|<td class=\"foot-os\"><a href=\"$program.html\">$program</a></td>|" "$out/$name.html.new"
done

# The build's own page lists the commands, each as mandoc writes a tagged
# list's tag:
#   <dt id="..."><a class="permalink" href="#..."><b>util/prune</b></a></dt>
# whose permalink becomes a link to the command's page, named as
# documenter::pageName() names it (diffmonger-zfs-util-prune).
html="$out/$program.html.new"
commands=$(sed -n 's|.*<a class="permalink" href="#[^"]*"><b>\([^<]*\)</b></a></dt>.*|\1|p' "$html")
[ -n "$commands" ] || die "$program.1: no command found to link"
for command in $commands; do
    sed -i "s|<a class=\"permalink\" href=\"#[^\"]*\"><b>$command</b></a></dt>|<a href=\"$program-${command//\//-}.html\"><b>$command</b></a></dt>|" "$html"
done

# The build's page last: it is what the build takes this script's work by.
for new in "$out/$program"-*.html.new "$html"; do
    mv "$new" "${new%.new}"
done

exit
}
