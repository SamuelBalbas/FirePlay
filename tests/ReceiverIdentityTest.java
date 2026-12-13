package org.fireplay;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Locale;
import java.util.Properties;
import java.util.UUID;

public final class ReceiverIdentityTest {
    private static ReceiverIdentity.Store fileStore(Path path) throws IOException {
        Properties properties = new Properties();
        if (Files.exists(path)) {
            try (var input = Files.newInputStream(path)) { properties.load(input); }
        }
        return new ReceiverIdentity.Store() {
            public String get(String key) { return properties.getProperty(key); }
            public boolean save(String mac, String pi) {
                properties.setProperty(ReceiverIdentity.MAC_KEY, mac);
                properties.setProperty(ReceiverIdentity.PI_KEY, pi);
                try (var output = Files.newOutputStream(path)) {
                    properties.store(output, null);
                    return true;
                } catch (IOException error) { return false; }
            }
        };
    }

    public static void main(String[] args) throws IOException {
        Path path = Files.createTempFile("fireplay-identity-test", ".properties");
        try {
            ReceiverIdentity first = ReceiverIdentity.load(fileStore(path));
            ReceiverIdentity reopened = ReceiverIdentity.load(fileStore(path));
            assert first.mac.matches("[0-9a-f]{2}(:[0-9a-f]{2}){5}");
            assert (Integer.parseInt(first.mac.substring(0, 2), 16) & 3) == 2;
            assert UUID.fromString(first.pi).version() == 4;
            assert first.mac.equals(reopened.mac) && first.pi.equals(reopened.pi);
            assert first.keyName().equals(reopened.keyName());
            assert first.raopName().equals(first.mac.replace(":", "").toUpperCase(Locale.ROOT) + "@FirePlay TV");
            System.out.println("Receiver identity: local unicast MAC, UUID and pairing key path persist across reopen");
        } finally {
            Files.delete(path);
        }
    }
}
