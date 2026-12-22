// For the shell renderer check only. Run on the emulator with app_process.
import java.security.KeyStore;
import java.security.cert.X509Certificate;
import java.util.Base64;
import javax.net.ssl.TrustManager;
import javax.net.ssl.TrustManagerFactory;
import javax.net.ssl.X509TrustManager;

public final class AndroidTestRoots {
    public static void main(String[] args) throws Exception {
        TrustManagerFactory factory = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm());
        factory.init((KeyStore) null);
        Base64.Encoder encoder = Base64.getMimeEncoder(64, new byte[] {10});
        for (TrustManager manager : factory.getTrustManagers()) {
            if (!(manager instanceof X509TrustManager)) continue;
            X509Certificate[] roots = ((X509TrustManager) manager).getAcceptedIssuers();
            if (roots.length == 0) throw new IllegalStateException("Empty Android trust store");
            for (X509Certificate root : roots) {
                System.out.println("-----BEGIN CERTIFICATE-----");
                System.out.println(encoder.encodeToString(root.getEncoded()));
                System.out.println("-----END CERTIFICATE-----");
            }
            return;
        }
        throw new IllegalStateException("No Android X509 trust manager");
    }
}
