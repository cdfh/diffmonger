#!/usr/bin/env bash
# What each shell does with a word that begins with = (the grammar's sign
# for one more value of a list), and with words beginning with other
# characters that could take its place. Run: bash leading-chars.sh
shells=(sh bash ksh zsh fish tcsh "busybox sh")
for w in '=ls' '=compression=lz4' '=-n' '=zfs' '=user@host' '=1' 'a=b' 'name:'; do
    printf '%-18s' "$w"
    for s in "${shells[@]}"; do
        printf ' %s:%s' "${s%% *}" "$($s -c "printf '[%s]' $w" 2>&1 | tr '\n' ' ')"
    done
    echo
done
for p in '+' ',' ':' '@' '%' '^'; do
    printf '%-2s' "$p"
    for s in "${shells[@]}"; do
        changed=
        for v in -n zfs user@host compression=lz4 1 a/b ''; do
            [ "$($s -c "printf '[%s]' $p$v" 2>/dev/null)" = "[$p$v]" ] || changed+=" $p$v"
        done
        printf ' %s:%s' "${s%% *}" "${changed:-ok}"
    done
    echo
done
