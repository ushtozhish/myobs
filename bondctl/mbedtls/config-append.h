
/* MyOBS (bondctl): libssh needs Mbed TLS with threading (its shared random generator is used from several
 * threads: the install and the status polling). Windows: libssh's own locks (threading_alt.h); elsewhere
 * pthreads. Appended to mbedtls_config.h of the private copy libssh is built with. */
#define MBEDTLS_THREADING_C
#if defined(_WIN32)
#define MBEDTLS_THREADING_ALT
#else
#define MBEDTLS_THREADING_PTHREAD
#endif
