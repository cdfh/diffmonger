#!/usr/bin/env python3
# Prints the table of the known-answer test of test/keys.cpp from the test
# vectors of X-Wing's Internet-Draft: for each, its seed, its encapsulation
# seed, the BLAKE2b-256 of its public key and of its ciphertext, and its
# shared secret.
#
#   test/x-wing-vectors.py test-vectors.json
#
# The file is spec/test-vectors.json of
# github.com/dconnolly/draft-connolly-cfrg-xwing-kem at commit 984c2f7, of the
# date of draft-11, which includes it as its Appendix C; its SHA-256 is
# 409efe197550b22985b4a0419418a0c5f2c2b193426c55bd998399ec8d3e614d.

import hashlib
import json
import sys


def blake2b256(hexadecimal):
    return hashlib.blake2b(bytes.fromhex(hexadecimal), digest_size=32).hexdigest()


with open(sys.argv[1]) as file:
    vectors = json.load(file)

for i, v in enumerate(vectors):
    assert v['sk'] == v['seed']
    print(f'    {{ /* vector {i} */')
    for name, value in (('seed', v['seed']), ('eseed', v['eseed']),
                        ('BLAKE2b-256(pk)', blake2b256(v['pk'])),
                        ('BLAKE2b-256(ct)', blake2b256(v['ct'])), ('ss', v['ss'])):
        if len(value) > 64:
            print(f'      "{value[:64]}"\n      "{value[64:]}",   /* {name} */')
        else:
            print(f'      "{value}",   /* {name} */')
    print('    },')
