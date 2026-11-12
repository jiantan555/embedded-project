#pragma once

// Relay CA for DEV_INSECURE_TLS=0. This file is included only when TLS
// verification is enabled. Add the CA as a raw-string variable, for example:
//
// static const char RELAY_ROOT_CA[] = R"EOF(
// -----BEGIN CERTIFICATE-----
// ...
// -----END CERTIFICATE-----
// )EOF";
//
// For the demo the firmware uses DEV_INSECURE_TLS=1 in include/secrets.h.
// Before a real deployment, set that to 0 and add the relay/Cloudflare CA here.
