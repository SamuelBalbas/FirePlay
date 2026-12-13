#include "crypto.h"
#include "dnssd.h"
#include "fireplay_diagnostic.h"

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void fireplay_dnssd_set_pi(dnssd_t *, const char *);
const char *fireplay_dnssd_get_pi(dnssd_t *);

static bool has_txt(const char *data, int length, const char *entry) {
    while (length > 0) {
        const unsigned size = (unsigned char)*data++;
        if (size == strlen(entry) && !memcmp(data, entry, size)) return true;
        data += size;
        length -= (int)size + 1;
    }
    return false;
}

int main(void) {
    char path[] = "/tmp/fireplay-identity-XXXXXX";
    const int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    int created = 0;
    ed25519_key_t *first = ed25519_key_generate("02:01:02:03:04:05", path, &created);
    assert(first && created);
    ed25519_key_t *second = ed25519_key_generate("02:01:02:03:04:05", path, &created);
    assert(second && !created);
    unsigned char first_key[ED25519_KEY_SIZE], second_key[ED25519_KEY_SIZE];
    ed25519_key_get_raw(first_key, first);
    ed25519_key_get_raw(second_key, second);
    assert(!memcmp(first_key, second_key, sizeof(first_key)));
    ed25519_key_destroy(first);
    ed25519_key_destroy(second);
    assert(unlink(path) == 0);

    const char pi[] = "1e27df72-ef57-4364-8cef-c4ec3800eab7";
    const char address[] = {2, 1, 2, 3, 4, 5};
    int error = 0, length = 0;
    dnssd_t *dnssd = dnssd_init("FirePlay TV", 11, address, sizeof(address), &error, 0);
    assert(dnssd && !error);
    fireplay_dnssd_set_pi(dnssd, pi);
    dnssd_set_pk(dnssd, "test-public-key");
    const char *txt = dnssd_get_airplay_txt(dnssd, &length);
    assert(has_txt(txt, length, "deviceid=02:01:02:03:04:05"));
    assert(has_txt(txt, length, "pi=1e27df72-ef57-4364-8cef-c4ec3800eab7"));
    assert(has_txt(txt, length, "pk=test-public-key"));
    assert(!strcmp(fireplay_dnssd_get_pi(dnssd), pi));
    assert(!(dnssd_get_airplay_features(dnssd) & 0x11));
    dnssd_destroy(dnssd);
    assert(!strcmp(fireplay_diagnostic_path("/play?secret-url=x"), "/play"));
    assert(!strcmp(fireplay_diagnostic_path("/unknown-secret"), "otra"));
    puts("Native identity: existing Ed25519 key is reused, TXT identity is consistent, diagnostics use an allowlist");
}
