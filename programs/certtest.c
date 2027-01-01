/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * CERTTEST: can we use every certificate in SYSTEM.TRUST? Each is signed
 * with its own key, so that we can check a real signature with it.
 */
#include <mbedtls/x509_crt.h>

#include <tims/channel.h>
#include <tims/encode.h>

int program(const char *parameter)
{
	static char base64[16384];
	char line[200], name[200] = "";
	size_t used = 0;
	bool inside = false;
	int good = 0, old = 0, bad = 0;
	long length;
	int d = dataset_open("SYSTEM.TRUST", OPEN_INPUT, 0, 0);

	(void)parameter;
	if (d < 0 || channel_prepare() < 0) {
		say("FAILED: %s", d < 0 ? error_text(d) : channel_text());
		return 12;
	}
	while ((length = get_record(d, line, sizeof(line) - 1)) >= 0) {
		line[length < 199 ? length : 199] = '\0';
		if (memcmp(line, "-----BEGIN", 10) == 0) {
			inside = true;
			used = 0;
		} else if (memcmp(line, "-----END", 8) == 0) {
			mbedtls_x509_crt c;
			uint32_t flags = 0;
			int error;

			inside = false;
			mbedtls_x509_crt_init(&c);
			error = mbedtls_x509_crt_parse_der(&c,
				(unsigned char *)base64,
				base64_decode(base64, base64, used));
			if (!error)
				error = mbedtls_x509_crt_verify(&c, &c, NULL,
					NULL, &flags, NULL, NULL);
			if (!error && mbedtls_x509_crt_get_ca_istrue(&c) == 1) {
				good++;
			} else if (flags == MBEDTLS_X509_BADCERT_BAD_MD) {
				old++;		/* SHA-1, and so refused */
			} else {
				bad++;
				say("%x %x %s", (unsigned int)-error, flags,
				    name);
			}
			mbedtls_x509_crt_free(&c);
		} else if (inside && used + (size_t)length < sizeof(base64)) {
			memcpy(base64 + used, line, (size_t)length);
			used += (size_t)length;
		} else {
			memcpy(name, line, sizeof(line));
		}
	}
	dataset_close(d, false);
	say("CERTTEST: %d good, %d old, %d bad", good, old, bad);
	return bad ? 8 : 0;
}
