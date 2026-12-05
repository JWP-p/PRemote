package app.premote.android;

import android.content.Context;
import android.content.SharedPreferences;
import android.security.keystore.KeyGenParameterSpec;
import android.security.keystore.KeyProperties;
import android.util.Base64;

import org.json.JSONObject;
import java.math.BigInteger;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.security.AlgorithmParameters;
import java.security.KeyFactory;
import java.security.KeyPair;
import java.security.KeyPairGenerator;
import java.security.KeyStore;
import java.security.MessageDigest;
import java.security.PrivateKey;
import java.security.PublicKey;
import java.security.SecureRandom;
import java.security.Signature;
import java.security.interfaces.ECPublicKey;
import java.security.spec.ECGenParameterSpec;
import java.security.spec.ECParameterSpec;
import java.security.spec.ECPoint;
import java.security.spec.ECPublicKeySpec;
import java.util.Arrays;
import java.util.UUID;
import javax.crypto.Cipher;
import javax.crypto.KeyAgreement;
import javax.crypto.KeyGenerator;
import javax.crypto.Mac;
import javax.crypto.SecretKey;
import javax.crypto.spec.GCMParameterSpec;
import javax.crypto.spec.SecretKeySpec;

final class DeviceKeys {
    private static final String IDENTITY = "premote.phone.identity";
    private static final String STORAGE = "premote.phone.storage";
    private static final String UNLOCK = "premote.phone.mac-lock";
    private static final String PAIRING_FORMAT = "pairing-format";
    private static final int CURRENT_FORMAT = 2;
    private static final SecureRandom random = new SecureRandom();
    private final KeyStore store;
    private final SharedPreferences settings;

    DeviceKeys(Context context) throws Exception {
        store = KeyStore.getInstance("AndroidKeyStore");
        store.load(null);
        settings = context.getSharedPreferences("premote-device", Context.MODE_PRIVATE);
        if (settings.getInt(PAIRING_FORMAT, 0) < CURRENT_FORMAT) {
            forget();
            DirectConnection.resetEnrollment(context);
            if (!settings.edit().putInt(PAIRING_FORMAT, CURRENT_FORMAT).commit()) {
                throw new IllegalStateException("pairing reset");
            }
        }
    }

    record Invitation(String origin, String group, String token, String mac, String secret, long expires, String enrollmentKey) {
        static Invitation parse(String text, boolean incoming) throws Exception {
            if (text == null || text.length() > 2000) throw new SecurityException();
            byte[] raw;
            byte[] signature = null;
            if (incoming) {
                if (!text.startsWith("PRemote2:")) throw new SecurityException();
                int separator = text.indexOf('.', 9);
                if (separator < 0) throw new SecurityException();
                raw = decode(text.substring(9, separator), -1);
                signature = decode(text.substring(separator + 1), -1);
            } else { raw = utf8(text); }
            JSONObject json = new JSONObject(new String(raw, StandardCharsets.UTF_8));
            Invitation invite = new Invitation(json.getString("url"), json.getString("group"), json.getString("phoneToken"),
                json.getString("macIdentity"), json.optString("secret"), json.optLong("expires"), json.optString("enrollmentKey"));
            if (!UUID.fromString(invite.group).toString().equals(invite.group)) throw new SecurityException();
            if (invite.directTarget() == null) throw new SecurityException();
            decode(invite.token, 32);
            PublicKey signer = publicKey(decode(invite.mac, 65));
            if (incoming) {
                Signature verifier = Signature.getInstance("SHA256withECDSA");
                verifier.initVerify(signer);
                verifier.update(utf8("PRemote2:"));
                verifier.update(raw);
                if (!verifier.verify(signature)) throw new SecurityException();
                decode(invite.secret, 32);
                if (invite.expires < System.currentTimeMillis()/1000L) throw new SecurityException();
                if (!invite.enrollmentKey.isEmpty() && !invite.enrollmentKey.matches("tskey-auth-[A-Za-z0-9_-]{12,220}")) {
                    throw new SecurityException();
                }
            }
            return invite;
        }

        DirectConnection.Target directTarget() { return DirectConnection.target(origin); }

        String activeEnrollmentKey() {
            return expires >= System.currentTimeMillis()/1000L ? enrollmentKey : "";
        }

        boolean canUpdateRoute(Invitation next) {
            var updated = next.directTarget();
            if (updated == null || !mac.equals(next.mac)) return false;
            String current = DirectConnection.endpoint(origin);
            return updated.endpoint().equals(current) && group.equals(next.group) && token.equals(next.token);
        }

        JSONObject stored() throws Exception {
            return new JSONObject().put("url", origin).put("group", group).put("phoneToken", token).put("macIdentity", mac);
        }
    }

    Invitation load() throws Exception {
        String sealed = settings.getString("device", null);
        if (sealed == null) return null;
        byte[] data = decode(sealed, -1);
        if (data.length < 29) throw new SecurityException();
        Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
        cipher.init(Cipher.DECRYPT_MODE, storage(), new GCMParameterSpec(128, data, 0, 12));
        return Invitation.parse(new String(cipher.doFinal(data, 12, data.length-12), StandardCharsets.UTF_8), false);
    }

    void save(Invitation invitation) throws Exception {
        Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
        cipher.init(Cipher.ENCRYPT_MODE, storage());
        byte[] encrypted = cipher.doFinal(utf8(invitation.stored().toString()));
        if (!settings.edit().putString("device", encode(combine(cipher.getIV(), encrypted))).commit()) {
            throw new IllegalStateException("device storage");
        }
    }

    void forget() throws Exception {
        if (!settings.edit().remove("device").remove(UNLOCK).commit()) throw new IllegalStateException("device storage");
        store.deleteEntry(IDENTITY);
        store.deleteEntry(STORAGE);
        store.deleteEntry(UNLOCK);
    }

    boolean hasUnlockPassword() { return settings.contains(UNLOCK); }

    void prepareUnlockKey() throws Exception {
        if (store.containsAlias(UNLOCK)) return;
        KeyGenerator generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore");
        generator.init(new KeyGenParameterSpec.Builder(UNLOCK, KeyProperties.PURPOSE_ENCRYPT | KeyProperties.PURPOSE_DECRYPT)
            .setBlockModes(KeyProperties.BLOCK_MODE_GCM).setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
            .setKeySize(256).setUserAuthenticationRequired(true)
            .setUserAuthenticationParameters(45, KeyProperties.AUTH_BIOMETRIC_STRONG | KeyProperties.AUTH_DEVICE_CREDENTIAL)
            .build());
        generator.generateKey();
    }

    void saveUnlockPassword(Invitation invite, byte[] password) throws Exception {
        Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
        cipher.init(Cipher.ENCRYPT_MODE, (SecretKey)store.getKey(UNLOCK, null));
        cipher.updateAAD(utf8(invite.group() + ":" + invite.mac()));
        if (!settings.edit().putString(UNLOCK, encode(combine(cipher.getIV(), cipher.doFinal(password)))).commit()) {
            throw new IllegalStateException("unlock storage");
        }
    }

    byte[] unlockPassword(Invitation invite) throws Exception {
        byte[] sealed = decode(settings.getString(UNLOCK, ""), -1);
        if (sealed.length < 29 || sealed.length > 156) throw new SecurityException();
        Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
        cipher.init(Cipher.DECRYPT_MODE, (SecretKey)store.getKey(UNLOCK, null), new GCMParameterSpec(128, sealed, 0, 12));
        cipher.updateAAD(utf8(invite.group() + ":" + invite.mac()));
        return cipher.doFinal(sealed, 12, sealed.length - 12);
    }

    void eraseUnlockPassword() throws Exception {
        if (!settings.edit().remove(UNLOCK).commit()) throw new IllegalStateException("unlock storage");
        store.deleteEntry(UNLOCK);
    }

    private SecretKey storage() throws Exception {
        SecretKey key = (SecretKey)store.getKey(STORAGE, null);
        if (key != null) return key;
        KeyGenerator generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore");
        generator.init(new KeyGenParameterSpec.Builder(STORAGE, KeyProperties.PURPOSE_ENCRYPT | KeyProperties.PURPOSE_DECRYPT)
            .setBlockModes(KeyProperties.BLOCK_MODE_GCM).setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
            .setKeySize(256).build());
        return generator.generateKey();
    }

    private KeyPair identity() throws Exception {
        PrivateKey privateKey = (PrivateKey)store.getKey(IDENTITY, null);
        if (privateKey != null) return new KeyPair(store.getCertificate(IDENTITY).getPublicKey(), privateKey);
        KeyPairGenerator generator = KeyPairGenerator.getInstance(KeyProperties.KEY_ALGORITHM_EC, "AndroidKeyStore");
        generator.initialize(new KeyGenParameterSpec.Builder(IDENTITY, KeyProperties.PURPOSE_SIGN)
            .setAlgorithmParameterSpec(new ECGenParameterSpec("secp256r1"))
            .setDigests(KeyProperties.DIGEST_SHA256).build());
        return generator.generateKeyPair();
    }

    String wirelessDebugAuthorization() throws Exception {
        KeyPairGenerator generator = KeyPairGenerator.getInstance("EC");
        generator.initialize(new ECGenParameterSpec("secp256r1"));
        KeyPair key = generator.generateKeyPair();
        Signature signature = Signature.getInstance("SHA256withECDSA");
        signature.initSign(identity().getPrivate());
        signature.update(utf8("PRemote/Android ADB/1/authorization"));
        signature.update((byte) 0);
        signature.update(publicBytes(key.getPublic()));
        return new JSONObject().put("privateKey", encode(key.getPrivate().getEncoded()))
            .put("authorization", encode(signature.sign())).toString();
    }

    record Reply(JSONObject hello, Channel channel, String code) {}

    Reply answer(JSONObject macHello, Invitation to, boolean proveInvitation) throws Exception {
        if (!"hello".equals(macHello.getString("op")) || !to.mac.equals(macHello.getString("id"))) throw new SecurityException();
        decode(macHello.getString("nonce"), 32);
        byte[] macTranscript = transcript(macHello, "mac", to.group, "");
        Signature checking = Signature.getInstance("SHA256withECDSA");
        checking.initVerify(publicKey(decode(to.mac, 65)));
        checking.update(macTranscript);
        if (!checking.verify(decode(macHello.getString("signature"), -1))) throw new SecurityException();
        PublicKey other = publicKey(decode(macHello.getString("ephemeral"), 65));
        KeyPairGenerator generator = KeyPairGenerator.getInstance("EC");
        generator.initialize(new ECGenParameterSpec("secp256r1"));
        KeyPair ephemeral = generator.generateKeyPair();
        KeyPair ours = identity();
        byte[] nonce = new byte[32];
        random.nextBytes(nonce);
        JSONObject phone = new JSONObject().put("op","hello").put("id", encode(publicBytes(ours.getPublic())))
            .put("ephemeral", encode(publicBytes(ephemeral.getPublic()))).put("nonce", encode(nonce));
        byte[] phoneTranscript = transcript(phone, "phone", to.group, macHello.getString("nonce"));
        Signature signing = Signature.getInstance("SHA256withECDSA");
        signing.initSign(ours.getPrivate());
        signing.update(phoneTranscript);
        phone.put("signature", encode(signing.sign()));
        if (proveInvitation) phone.put("proof", encode(hmac(decode(to.secret, 32), phoneTranscript)));
        KeyAgreement agreement = KeyAgreement.getInstance("ECDH");
        agreement.init(ephemeral.getPrivate());
        agreement.doPhase(other, true);
        byte[] salt = MessageDigest.getInstance("SHA-256").digest(combine(macTranscript, phoneTranscript));
        byte[] extracted = hmac(salt, agreement.generateSecret());
        byte[] read = hmac(extracted, combine(utf8("PRemote/1/mac"), new byte[]{1}));
        byte[] write = hmac(extracted, combine(utf8("PRemote/1/phone"), new byte[]{1}));
        long number = Integer.toUnsignedLong(ByteBuffer.wrap(salt).getInt()) % 1_000_000;
        return new Reply(phone, new Channel(write, read), String.format(java.util.Locale.ROOT, "%06d", number));
    }

    static final class Channel {
        private final SecretKeySpec write;
        private final SecretKeySpec read;
        private long sent, received;
        Channel(byte[] write, byte[] read) {
            this.write = new SecretKeySpec(write, "AES");
            this.read = new SecretKeySpec(read, "AES");
        }

        byte[] seal(byte[] payload) throws Exception {
            if (sent == Long.MAX_VALUE) throw new SecurityException();
            byte[] sequence = ByteBuffer.allocate(8).putLong(sent+1).array();
            Cipher aes = Cipher.getInstance("AES/GCM/NoPadding");
            aes.init(Cipher.ENCRYPT_MODE, write, new GCMParameterSpec(128, combine(new byte[4], sequence)));
            byte[] result = combine(sequence, aes.doFinal(payload));
            sent++;
            return result;
        }

        byte[] open(byte[] record) throws Exception {
            if (record.length < 25 || record.length > 1_048_576 || received == Long.MAX_VALUE ||
                ByteBuffer.wrap(record).getLong() != received+1) throw new SecurityException();
            Cipher aes = Cipher.getInstance("AES/GCM/NoPadding");
            aes.init(Cipher.DECRYPT_MODE, read, new GCMParameterSpec(128, combine(new byte[4], Arrays.copyOf(record,8))));
            byte[] clear = aes.doFinal(record, 8, record.length-8);
            received++;
            return clear;
        }
    }

    private static byte[] transcript(JSONObject fields, String role, String group, String challenge) throws Exception {
        return utf8(String.join("/", "PRemote/1", role, group, fields.getString("id"), fields.getString("ephemeral"),
            fields.getString("nonce"), challenge));
    }

    private static byte[] hmac(byte[] key, byte[] body) throws Exception {
        Mac mac = Mac.getInstance("HmacSHA256");
        mac.init(new SecretKeySpec(key, "HmacSHA256"));
        return mac.doFinal(body);
    }

    private static PublicKey publicKey(byte[] raw) throws Exception {
        if (raw.length != 65 || raw[0] != 4) throw new SecurityException();
        AlgorithmParameters algorithm = AlgorithmParameters.getInstance("EC");
        algorithm.init(new ECGenParameterSpec("secp256r1"));
        ECPoint point = new ECPoint(new BigInteger(1,Arrays.copyOfRange(raw,1,33)), new BigInteger(1,Arrays.copyOfRange(raw,33,65)));
        return KeyFactory.getInstance("EC").generatePublic(new ECPublicKeySpec(point, algorithm.getParameterSpec(ECParameterSpec.class)));
    }

    private static byte[] publicBytes(PublicKey key) {
        ECPoint point = ((ECPublicKey)key).getW();
        byte[] raw = new byte[65];
        raw[0] = 4;
        for (int offset : new int[]{1,33}) {
            byte[] value = (offset == 1 ? point.getAffineX() : point.getAffineY()).toByteArray();
            int count = Math.min(32, value.length);
            System.arraycopy(value, value.length-count, raw, offset+32-count, count);
        }
        return raw;
    }

    private static byte[] decode(String input, int count) {
        byte[] result = Base64.decode(input,Base64.NO_WRAP);
        if ((count >= 0 && result.length != count) || !encode(result).equals(input)) throw new SecurityException();
        return result;
    }
    private static String encode(byte[] bytes) { return Base64.encodeToString(bytes,Base64.NO_WRAP); }
    static byte[] utf8(String text) { return text.getBytes(StandardCharsets.UTF_8); }
    static byte[] combine(byte[] one, byte[] two) {
        byte[] result = Arrays.copyOf(one,one.length+two.length);
        System.arraycopy(two,0,result,one.length,two.length);
        return result;
    }
}
