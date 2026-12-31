#!/usr/bin/env bash
{

# Checks the website (cmake/site.cmake runs it after every build of the
# site):
#
#   tools/site/check-links.sh <site directory>
#
# Every relative link and image of every page must name a file of the
# site, and a link's fragment an id of the page it names. Fails, listing
# each one that does not. Links to other sites are not followed.

set -o errexit -o nounset -o pipefail

[ $# -eq 1 ] || { printf "usage: %s <site directory>\n" "$0" >&2; exit 1; }
site=$(realpath "$1")

dead=0
while IFS= read -r -d '' page; do
    while IFS= read -r target; do
        case $target in
            *:*|//*) continue ;;
        esac
        path=${target%%#*}
        fragment=
        [[ $target == *"#"* ]] && fragment=${target#*#}
        if [ -z "$path" ]; then
            file=$page
        else
            file=$(realpath -m "$(dirname "$page")/$path")
        fi
        if [[ $file != "$site"/* || ! -f $file ]]; then
            printf "%s: %s: no such file in the site\n" "${page#"$site"/}" "$target" >&2
            dead=1
        elif [ -n "$fragment" ] && ! grep -q -F "id=\"$fragment\"" "$file"; then
            printf "%s: %s: no such id in the page\n" "${page#"$site"/}" "$target" >&2
            dead=1
        fi
    done < <(grep -o -E '(href|src)="[^"]*"' "$page" | sed -E 's/^(href|src)="(.*)"$/\2/' | sort -u)
done < <(find "$site" -name '*.html' -print0)

exit $dead
}
