/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include <time.h>

#include <mbedtls/memory_buffer_alloc.h>
#include <mbedtls/platform.h>
#include <mbedtls/platform_time.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

#include <tims/channel.h>
#include <tims/encode.h>

#define HEAP_SIZE	(4UL << 20)	/* only what is used takes storage */
#define CERTIFICATE_MAX	16384		/* in base64 */
#define SECONDS_1900_TO_1970 2208988800UL

static long connection;
static bool open, secure, receiving, ended;
static struct net_receive in;
static size_t in_at, in_length;
static struct net_sending out;
static unsigned long limit;		/* of the call that is going on */
static long failure;			/* of the network, behind TLS */
static char text[200];

static mbedtls_ssl_context ssl;
static mbedtls_ssl_config config;

static long fail(long error, const char *why)
{
	format(text, sizeof(text), "%s", why ? why : error_text(error));
	return error;
}

/* ---- The network ------------------------------------------------------ */

static long wait_within(ecb_t *ecb, unsigned long seconds)
{
	static ecb_t timer;
	ecb_t *const events[2] = { ecb, &timer };

	timer_start(&timer, seconds * 100);
	while (!(*ecb & ECB_POSTED) && !(timer & ECB_POSTED))
		wait_any(events, 2);
	return *ecb & ECB_POSTED ? 0 : -E_TIMEOUT;
}

static void disconnect(void)
{
	if (!open)
		return;
	open = false;
	net_close(connection);
	if (receiving)			/* it ends now */
		wait_for(&in.ecb);
	receiving = false;
}

static long raw_send(const unsigned char *data, size_t length)
{
	long result;

	if (length > NET_DATA_MAX)
		length = NET_DATA_MAX;
	result = open ? net_send_start(connection, &out, data, length)
		      : -E_CLOSED;
	if (result < 0)
		return result;
	/* TLS may have to answer something while we only look for input. */
	result = wait_within(&out.ecb, limit ? limit : 30);
	if (result < 0) {
		disconnect();
		wait_for(&out.ecb);
		return result;
	}
	result = net_send_result(&out);
	return result < 0 ? result : (long)length;
}

/* Like channel_receive(), but without encryption */
static long raw_receive(unsigned char *to, size_t size)
{
	size_t part;
	long result;

	if (in_at == in_length) {
		if (ended)
			return 0;
		if (!open)
			return -E_CLOSED;
		if (!receiving) {
			result = net_receive_start(connection, &in);
			if (result < 0)
				return result;
			receiving = true;
		}
		if (!limit && !(in.ecb & ECB_POSTED))
			return -E_WAIT;
		result = wait_within(&in.ecb, limit);
		if (result < 0) {
			disconnect();
			return result;
		}
		receiving = false;
		in_at = in_length = 0;
		result = net_receive_result(&in);
		if (result < 0)
			return result;
		ended = result == 0;
		in_length = (size_t)result;
	}
	part = in_length - in_at < size ? in_length - in_at : size;
	memcpy(to, in.data + in_at, part);
	in_at += part;
	return (long)part;
}

/* ---- What Mbed TLS needs ---------------------------------------------- */

static int tls_send(void *context, const unsigned char *data, size_t length)
{
	long result = raw_send(data, length);

	(void)context;
	if (result >= 0)
		return (int)result;
	failure = result;
	return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int tls_receive(void *context, unsigned char *to, size_t size)
{
	long result = raw_receive(to, size);

	(void)context;
	if (result >= 0)
		return (int)result;
	if (result == -E_WAIT)
		return MBEDTLS_ERR_SSL_WANT_READ;
	failure = result;
	return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

/* Only the real thing will do: the fallback in the supervisor will not. */
psa_status_t mbedtls_psa_external_get_random(
	mbedtls_psa_external_random_context_t *context, uint8_t *to,
	size_t size, size_t *length)
{
	(void)context;
	for (*length = 0; *length < size; ) {
		size_t part = size - *length < 256 ? size - *length : 256;

		if (SVC(SVC_RANDOM, to + *length, part, 0) != 0)
			return PSA_ERROR_INSUFFICIENT_ENTROPY;
		*length += part;
	}
	return PSA_SUCCESS;
}

static time_t now(time_t *to)
{
	time_t t = (time_t)(clock_now() / CLOCK_SECOND -
			    SECONDS_1900_TO_1970);

	if (to)
		*to = t;
	return t;
}

mbedtls_ms_time_t mbedtls_ms_time(void)
{
	return (mbedtls_ms_time_t)(clock_now() / (CLOCK_SECOND / 1000));
}

struct tm *mbedtls_platform_gmtime_r(const mbedtls_time_t *time,
				     struct tm *to)
{
	char date[20];
	const char *p = date;
	int *const fields[6] = { &to->tm_year, &to->tm_mon, &to->tm_mday,
				 &to->tm_hour, &to->tm_min, &to->tm_sec };

	memset(to, 0, sizeof(*to));
	format_time(date, ((unsigned long)*time + SECONDS_1900_TO_1970) *
			  CLOCK_SECOND);
	for (int i = 0; i < 6; i++, p++)
		for (; *p >= '0' && *p <= '9'; p++)
			*fields[i] = *fields[i] * 10 + *p - '0';
	to->tm_year -= 1900;
	to->tm_mon--;
	return to;
}

static int no_snprintf(char *to, size_t size, const char *f, ...)
{
	(void)f;			/* only for texts that we do not use */
	if (size > 0)
		to[0] = '\0';
	return -1;
}

/* ---- Certificates ----------------------------------------------------- */

static bool contains(const unsigned char *data, size_t length,
		     const unsigned char *what, size_t size)
{
	for (; length >= size; data++, length--)
		if (*data == *what && memcmp(data, what, size) == 0)
			return true;
	return false;
}

/* Take those from a dataset that may have signed a certificate. */
static bool find_issuers(const char *dataset, const mbedtls_x509_crt *child,
			 mbedtls_x509_crt *found)
{
	static char base64[CERTIFICATE_MAX];
	unsigned char *der = (unsigned char *)base64;
	size_t used = 0;
	bool inside = false;
	char line[200];
	long length;
	int d = dataset_open(dataset, OPEN_INPUT, 0, 0);

	if (d < 0)
		return false;
	while ((length = get_record(d, line, sizeof(line))) >= 0) {
		if (length > (long)sizeof(line))
			length = sizeof(line);
		if (length > 10 && memcmp(line, "-----BEGIN", 10) == 0) {
			inside = true;
			used = 0;
		} else if (length > 8 && memcmp(line, "-----END", 8) == 0) {
			used = inside ? base64_decode(der, base64, used) : 0;
			inside = false;
			/* To find its name is quicker than to parse it. */
			if (contains(der, used, child->issuer_raw.p,
				     child->issuer_raw.len))
				mbedtls_x509_crt_parse_der(found, der, used);
		} else if (inside && used + (size_t)length < sizeof(base64)) {
			memcpy(base64 + used, line, (size_t)length);
			used += (size_t)length;
		}
	}
	dataset_close(d, false);
	return true;
}

static int get_issuers(void *context, const mbedtls_x509_crt *child,
		       mbedtls_x509_crt **candidates)
{
	mbedtls_x509_crt *found = mbedtls_calloc(1, sizeof(*found));

	(void)context;
	if (!found)
		return MBEDTLS_ERR_X509_ALLOC_FAILED;
	mbedtls_x509_crt_init(found);
	find_issuers("SYSTEM.TRUST", child, found);
	find_issuers("SYSTEM.TRUST.LOCAL", child, found);
	*candidates = found;
	return 0;
}

static const char *certificate_problem(const char *host)
{
	static char why[200];
	uint32_t flags = mbedtls_ssl_get_verify_result(&ssl);

	if (flags == 0 || flags == (uint32_t)-1)
		return NULL;
	format(why, sizeof(why), "the certificate of %s %s", host,
	       flags & MBEDTLS_X509_BADCERT_CN_MISMATCH
		       ? "is for another name" :
	       flags & MBEDTLS_X509_BADCERT_EXPIRED ? "has expired" :
	       flags & MBEDTLS_X509_BADCERT_FUTURE
		       ? "is not valid yet; is our clock right?" :
	       flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED
		       ? "comes from someone we do not trust" :
	       flags & (MBEDTLS_X509_BADCERT_BAD_MD |
			MBEDTLS_X509_BADCERT_BAD_PK |
			MBEDTLS_X509_BADCERT_BAD_KEY)
		       ? "is signed in a way that is no longer safe"
		       : "is not right");
	return why;
}

/* ---- Encryption ------------------------------------------------------- */

long channel_prepare(void)
{
	static bool ready;
	unsigned char *heap, probe;

	if (ready)
		return 0;
	if (SVC(SVC_RANDOM, &probe, 1, 0) != 0)
		return fail(-E_SECURE, "this machine has no random numbers "
			    "that are good enough to encrypt with");
	heap = getmain(HEAP_SIZE);
	if (!heap)
		return fail(-E_LIMIT, NULL);
	mbedtls_memory_buffer_alloc_init(heap, HEAP_SIZE);
	mbedtls_platform_set_snprintf(no_snprintf);
	mbedtls_platform_set_time(now);
	if (psa_crypto_init() != PSA_SUCCESS)
		return fail(-E_SECURE, "encryption cannot be started");
	mbedtls_ssl_init(&ssl);
	mbedtls_ssl_config_init(&config);
	if (mbedtls_ssl_config_defaults(&config, MBEDTLS_SSL_IS_CLIENT,
					MBEDTLS_SSL_TRANSPORT_STREAM,
					MBEDTLS_SSL_PRESET_DEFAULT) != 0)
		return fail(-E_LIMIT, NULL);
	mbedtls_ssl_conf_authmode(&config, MBEDTLS_SSL_VERIFY_REQUIRED);
	mbedtls_ssl_conf_ca_cb(&config, get_issuers, NULL);
	if (mbedtls_ssl_setup(&ssl, &config) != 0)
		return fail(-E_LIMIT, NULL);
	mbedtls_ssl_set_bio(&ssl, NULL, tls_send, tls_receive, NULL);
	ready = true;
	return 0;
}

/* Explain an error of Mbed TLS, and turn it into one of ours. */
static long tls_failed(int error, const char *host)
{
	const char *why = host ? certificate_problem(host) : NULL;
	long result = failure ? failure : -E_SECURE;

	disconnect();
	secure = false;
	if (failure)
		return fail(failure, NULL);
	if (why)
		return fail(result, why);
	switch (error) {
	case MBEDTLS_ERR_SSL_CONN_EOF:
		return fail(-E_CLOSED, host ? "the server closed the "
			    "connection when we wanted to encrypt it"
			    : "the connection was cut off");
	case MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE:
		return fail(result, "the server refuses to encrypt with us");
	case MBEDTLS_ERR_SSL_INVALID_RECORD:
	case MBEDTLS_ERR_SSL_UNEXPECTED_MESSAGE:
		return fail(result, host ? "the server does not speak TLS here"
			    : "what came makes no sense");
	case MBEDTLS_ERR_SSL_INVALID_MAC:
		return fail(result, "someone has changed what was sent");
	case MBEDTLS_ERR_SSL_BAD_PROTOCOL_VERSION:
	case MBEDTLS_ERR_SSL_HANDSHAKE_FAILURE:
		return fail(result, "the server knows no way to encrypt that "
			    "is safe enough");
	case MBEDTLS_ERR_SSL_ALLOC_FAILED:
		return fail(-E_LIMIT, NULL);
	}
	format(text, sizeof(text), "encryption failed (-%x)",
	       (unsigned int)-error);
	return result;
}

long channel_secure(const char *host, unsigned long seconds)
{
	long result = channel_prepare();
	int error;

	limit = seconds;
	failure = 0;
	/* What came before counts as sent by anyone at all. */
	if (result == 0 && channel_pending())
		result = fail(-E_SECURE, "the server said something before "
			      "the encryption began");
	if (result < 0) {
		disconnect();
		return result;
	}
	error = mbedtls_ssl_session_reset(&ssl);
	if (error == 0)
		error = mbedtls_ssl_set_hostname(&ssl, host);
	while (error == 0 && !mbedtls_ssl_is_handshake_over(&ssl)) {
		error = mbedtls_ssl_handshake_step(&ssl);
		if (error == MBEDTLS_ERR_SSL_WANT_READ ||
		    error == MBEDTLS_ERR_SSL_WANT_WRITE)
			error = 0;
	}
	/* It must have been checked, whatever else may have happened. */
	if (error == 0 && mbedtls_ssl_get_verify_result(&ssl) != 0)
		error = MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;
	if (error)
		return tls_failed(error, host);
	secure = true;
	format(text, sizeof(text), "%s, %s", mbedtls_ssl_get_version(&ssl),
	       mbedtls_ssl_get_ciphersuite(&ssl));
	return 0;
}

/* ---- For everyone ----------------------------------------------------- */

long channel_open(const char *host, int port, bool encrypt,
		  unsigned long seconds)
{
	long result;

	channel_close();
	result = net_open(host, port);
	if (result < 0)
		return fail(result, NULL);
	connection = result;
	open = true;
	secure = ended = false;
	in_at = in_length = 0;
	return encrypt ? channel_secure(host, seconds) : 0;
}

bool channel_is_secure(void)
{
	return secure;
}

long channel_send(const void *data, size_t length, unsigned long seconds)
{
	const unsigned char *from = data;

	limit = seconds;
	failure = 0;
	while (length > 0) {
		long result;

		if (secure) {
			result = mbedtls_ssl_write(&ssl, from, length);
			if (result == MBEDTLS_ERR_SSL_WANT_READ ||
			    result == MBEDTLS_ERR_SSL_WANT_WRITE)
				continue;
			if (result < 0)
				return tls_failed((int)result, NULL);
		} else {
			result = raw_send(from, length);
			if (result < 0) {
				disconnect();
				return fail(result, NULL);
			}
		}
		from += result;
		length -= (size_t)result;
	}
	return 0;
}

long channel_receive(void *to, size_t size, unsigned long seconds)
{
	long result;

	limit = seconds;
	failure = 0;
	if (!secure) {
		result = raw_receive(to, size);
		if (result < 0 && result != -E_WAIT) {
			disconnect();
			fail(result, NULL);
		}
		return result;
	}
	do
		result = mbedtls_ssl_read(&ssl, to, size);
	while (result == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET ||
	       (result == MBEDTLS_ERR_SSL_WANT_READ && seconds));
	if (result == MBEDTLS_ERR_SSL_WANT_READ)
		return -E_WAIT;
	if (result == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
		return 0;
	/* Without a word, it may be cut off: then this is not the end. */
	if (result == 0)
		result = MBEDTLS_ERR_SSL_CONN_EOF;
	return result < 0 ? tls_failed((int)result, NULL) : result;
}

ecb_t *channel_ecb(void)
{
	return &in.ecb;
}

bool channel_pending(void)
{
	return in_at < in_length ||
	       (secure && mbedtls_ssl_get_bytes_avail(&ssl) > 0);
}

void channel_close(void)
{
	if (open && secure) {
		limit = 5;
		mbedtls_ssl_close_notify(&ssl);
	}
	secure = false;
	disconnect();
}

const char *channel_text(void)
{
	return text;
}
