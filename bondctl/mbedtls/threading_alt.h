/* MyOBS: Mbed TLS threading for libssh on Windows (MBEDTLS_THREADING_ALT).
 * libssh hands its own mutex callbacks to mbedtls_threading_set_alt(); they take a «void **», so the mutex is
 * one pointer (libssh's Windows lock: a CRITICAL_SECTION it allocates). Copied next to mbedtls_config.h by
 * ci/build-app.ps1 for the private Mbed TLS that libssh is built with (bondctl). */
#ifndef MYOBS_MBEDTLS_THREADING_ALT_H
#define MYOBS_MBEDTLS_THREADING_ALT_H
typedef struct mbedtls_threading_mutex_t {
	void *lock;
} mbedtls_threading_mutex_t;
#endif
