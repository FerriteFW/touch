#pragma once
#include <stdbool.h>
/* The panel's own TLS identity for https: an EC P-256 key and a self-signed certificate for <hostname>.local, made
 * on the first start and kept in NVS ("tls"). Browsers warn once (it isn't from a CA), then treat the page as
 * secure. */
bool tls_identity(const char **cert_pem, const char **key_pem);
