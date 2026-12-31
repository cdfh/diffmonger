#!/usr/bin/env bash
# external-command-test through a real ssh and sshd, on this machine, for each
# login shell, and what ssh exits with for several failures. For a throwaway
# machine only: run as root, it adds a user called "user". Run from the
# repository's top: bash test/experiments/ssh-quoting-shells/real-sshd.sh
set -u
S=$(mktemp -d); chmod 755 $S; B=$PWD
id user >/dev/null 2>&1 || useradd --create-home user
usermod -p '*' user
ssh-keygen -q -t ed25519 -N '' -f $S/host; ssh-keygen -q -t ed25519 -N '' -f $S/id
cp $S/id.pub $S/authorized; chmod 644 $S/authorized
mkdir -p /run/sshd
cat > $S/sshd_config <<C
Port 2222
ListenAddress 127.0.0.1
HostKey $S/host
PidFile $S/pid
AuthorizedKeysFile $S/authorized
StrictModes no
UsePAM no
PasswordAuthentication no
MaxSessions 100
AcceptEnv LC_ALL
C
/usr/sbin/sshd -f $S/sshd_config -E $S/sshd.log || exit 1
printf 'HostName 127.0.0.1\nIdentityFile %s\nStrictHostKeyChecking no\nUserKnownHostsFile %s\nLogLevel ERROR\nControlMaster auto\nControlPath %s\nControlPersist 20\nSendEnv LC_ALL\n' $S/id $S/known $S/ctl > $S/config
mkdir $S/bin; printf '#!/bin/sh\nexec /usr/bin/ssh -F %s "$@"\n' $S/config > $S/bin/ssh; chmod +x $S/bin/ssh
for shell in /usr/bin/dash /bin/bash /usr/bin/zsh /usr/bin/ksh /usr/bin/fish /usr/bin/tcsh; do
  usermod -s $shell user
  for l in C C.UTF-8; do
    export LC_ALL=$l
    $B/build/external-command-test $S/bin 200 >$S/out 2>&1; r=$?
    echo "$shell $l: exit $r, $(tail -n1 $S/out | cut -c1-150)"
  done
  $S/bin/ssh -p 2222 -O exit user@host 2>/dev/null
done
# What ssh exits with, no connection shared (the status says little).
r() { /usr/bin/ssh -F none -i $S/id -o HostName=127.0.0.1 -o StrictHostKeyChecking=no \
          -o UserKnownHostsFile=$S/known -o LogLevel=ERROR "$@" >/dev/null 2>&1; echo $?; }
for shell in /usr/bin/dash /bin/bash /usr/bin/zsh /usr/bin/tcsh; do
  usermod -s $shell user
  echo "$shell: exits 255: $(r -p 2222 user@h sh -c "'exit 255'"), killed: $(r -p 2222 user@h sh -c "'kill -9 \$\$'"), not found: $(r -p 2222 user@h sh -c "'exec nosuch'")"
done
echo "unreachable: $(r -p 1 user@h true), no login: $(r -p 2222 nobody2@h true)"
kill "$(cat $S/pid)"
