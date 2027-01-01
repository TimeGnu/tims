# Software from elsewhere

| Directory | What        | Version | Licence                      |
| --------- | ----------- | ------- | ---------------------------- |
| `lwip/`   | lwIP TCP/IP | 2.2.1   | 3-clause BSD, `lwip/COPYING` |
| `mbedtls/` | Mbed TLS with TF-PSA-Crypto | 4.1.2 | GPL-2.0-or-later (or Apache-2.0), `mbedtls/LICENSE` |

The files in `lwip/` and `mbedtls/` are unchanged copies of those that TIMS
needs, from <https://github.com/lwip-tcpip/lwip> and from the archive
`mbedtls-4.1.2.tar.bz2` at <https://github.com/Mbed-TLS/mbedtls/releases>,
whose SHA-256 is
`392215e5e4846df04e2f4c4516079303bd73edde837d8f3e68fb4d4d7ddf0126`. Mbed TLS
4.1 gets security fixes until March 2029. `port/` is part of TIMS and fits
them to it.

`../system/trust.pem` has the certificates that Mozilla trusts, under the
MPL-2.0. Mozilla changes the list now and then, so it should be renewed.
