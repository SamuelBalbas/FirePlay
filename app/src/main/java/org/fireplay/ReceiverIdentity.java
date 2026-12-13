package org.fireplay;

import java.security.SecureRandom;
import java.util.Locale;
import java.util.UUID;

final class ReceiverIdentity {
    static final String NAME = "FirePlay TV";
    static final String MAC_KEY = "receiver_mac_v2";
    static final String PI_KEY = "receiver_pi_v2";

    interface Store {
        String get(String key);
        boolean save(String mac, String pi);
    }

    final String mac;
    final String pi;

    private ReceiverIdentity(String mac, String pi) {
        this.mac = mac;
        this.pi = pi;
    }

    static ReceiverIdentity load(Store store) {
        String mac = store.get(MAC_KEY);
        String pi = store.get(PI_KEY);
        if (mac != null && mac.matches("(?i)[0-9a-f]{2}(:[0-9a-f]{2}){5}") &&
                (Integer.parseInt(mac.substring(0, 2), 16) & 3) == 2 &&
                pi != null && pi.matches("(?i)[0-9a-f]{8}(-[0-9a-f]{4}){3}-[0-9a-f]{12}")) {
            return new ReceiverIdentity(mac.toLowerCase(Locale.ROOT), UUID.fromString(pi).toString());
        }

        byte[] address = new byte[6];
        new SecureRandom().nextBytes(address);
        address[0] = (byte) ((address[0] & 0xFC) | 0x02);
        mac = String.format(Locale.ROOT, "%02x:%02x:%02x:%02x:%02x:%02x",
                address[0], address[1], address[2], address[3], address[4], address[5]);
        pi = UUID.randomUUID().toString();
        if (!store.save(mac, pi)) throw new IllegalStateException("Receiver identity persistence failed");
        return new ReceiverIdentity(mac, pi);
    }

    String raopName() { return mac.replace(":", "").toUpperCase(Locale.ROOT) + "@" + NAME; }
    String keyName() { return "receiver-" + pi + ".key"; }
}
