package app.premote.android;

import android.content.Context;

import org.json.JSONObject;

import java.io.DataInputStream;
import java.net.Socket;
import java.nio.charset.StandardCharsets;

final class PhoneTools {
    static final int SCREEN = 4, TAP = 5, APK_UPLOAD = 6, INSTALL = 7, APK_STATUS = 8;

    static JSONObject error(String code) throws Exception { return new JSONObject().put("error", code); }

    static JSONObject handle(Context context, int operation, DataInputStream input, Socket socket) throws Exception {
        int length = input.readInt();
        if (operation == APK_UPLOAD) {
            socket.setSoTimeout(25_000);
            return PhoneApkInstall.receive(context, input, length);
        }
        if (length < 0 || length > 512) return error("invalid_payload");
        if (length == 0) {
            return switch (operation) {
                case SCREEN -> PhoneScreenService.screenshot();
                case APK_STATUS -> PhoneApkInstall.status(context);
                default -> error("invalid_payload");
            };
        }
        byte[] bytes = new byte[length];
        input.readFully(bytes);
        JSONObject request = new JSONObject(new String(bytes, StandardCharsets.UTF_8));
        return switch (operation) {
            case TAP -> PhoneScreenService.tap(request);
            case INSTALL -> request.optBoolean("cancel")
                ? PhoneApkInstall.cancel(context, request.getString("sha256"))
                : PhoneApkInstall.install(context, request.getString("sha256"), request.optBoolean("retry"));
            default -> error("invalid_payload");
        };
    }
}
