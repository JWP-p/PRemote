package app.premote.android;

import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaFormat;
import android.view.Surface;
import java.nio.ByteBuffer;
import java.util.ArrayDeque;
import java.util.TreeMap;

final class Video {
    record Region(float x, float y, float width, float height) {
        boolean valid() {
            return x >= 0 && y >= 0 && width > .05f && height > .05f && x+width <= 1.001f && y+height <= 1.001f;
        }
    }
    record Frame(long index, int width, int height, Region region) {}
    private record Packet(Frame frame, byte[] data, long queuedAt) {}

    private static final byte[] START = {0,0,0,1};
    private static final int FRAME_MICROS = 16667;
    private final ArrayDeque<Packet> pending = new ArrayDeque<>();
    private final TreeMap<Long, Frame> submitted = new TreeMap<>();
    private final MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
    private MediaCodec codec;
    private long previous;
    private int codecWidth, codecHeight;
    boolean needsKeyframe;

    void add(byte[] clear, Surface surface) throws Exception {
        if (clear.length < 35 || clear[0] != 1 || surface == null || !surface.isValid()) return;
        ByteBuffer buffer = ByteBuffer.wrap(clear);
        buffer.get();
        long number = buffer.getLong();
        int width = Short.toUnsignedInt(buffer.getShort());
        int height = Short.toUnsignedInt(buffer.getShort());
        Region region = new Region(buffer.getFloat(),buffer.getFloat(),buffer.getFloat(),buffer.getFloat());
        int count = Byte.toUnsignedInt(buffer.get());
        if (number <= 0 || (previous != 0 && number <= previous) ||
            width < 4 || height < 4 || width > 1920 || height > 1920 || !region.valid() ||
            (count != 0 && count != 2)) throw new SecurityException();
        boolean key = count == 2;
        byte[][] codecData = new byte[count][];
        for (int i=0; i<count; i++) {
            int size = Short.toUnsignedInt(buffer.getShort());
            if (size < 1 || size >= 4096 || size >= buffer.remaining()) throw new SecurityException();
            codecData[i] = new byte[size];
            buffer.get(codecData[i]);
        }
        if (!key && (codec == null || needsKeyframe || number != previous+1 || width != codecWidth || height != codecHeight)) {
            recover();
            return;
        }
        if (key && (codec == null || width != codecWidth || height != codecHeight)) {
            close();
            codec = MediaCodec.createDecoderByType(MediaFormat.MIMETYPE_VIDEO_AVC);
            try {
                MediaFormat format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC,width,height);
                format.setByteBuffer("csd-0",ByteBuffer.wrap(DeviceKeys.combine(START,codecData[0])));
                format.setByteBuffer("csd-1",ByteBuffer.wrap(DeviceKeys.combine(START,codecData[1])));
                if (codec.getCodecInfo().getCapabilitiesForType(MediaFormat.MIMETYPE_VIDEO_AVC)
                    .isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_LowLatency)) {
                    format.setInteger(MediaFormat.KEY_LOW_LATENCY,1);
                }
                codec.configure(format,surface,null,0);
                codec.start();
                codecWidth = width;
                codecHeight = height;
            } catch (Exception failure) {
                close();
                throw failure;
            }
        }
        byte[] bytes = new byte[buffer.remaining()];
        buffer.get(bytes);
        ByteBuffer annex = ByteBuffer.wrap(bytes);
        while (annex.remaining() >= 4) {
            int offset = annex.position();
            int length = annex.getInt();
            if (length <= 0 || length > annex.remaining()) throw new SecurityException();
            System.arraycopy(START,0,bytes,offset,4);
            annex.position(annex.position()+length);
        }
        if (annex.hasRemaining()) throw new SecurityException();
        long now = System.nanoTime();
        submit(now);
        if (pending.size() >= 4) recover();
        if (needsKeyframe && !key) return;
        if (key && number != previous+1) pending.clear();
        previous = number;
        needsKeyframe = false;
        pending.addLast(new Packet(new Frame(number,width,height,region),bytes,now));
        submit(now);
    }

    private void submit(long now) {
        if (codec == null) return;
        while (!pending.isEmpty()) {
            Packet packet = pending.getFirst();
            if (now-packet.queuedAt > 75_000_000) { recover(); return; }
            int slot = codec.dequeueInputBuffer(0);
            if (slot < 0) return;
            ByteBuffer buffer = codec.getInputBuffer(slot);
            if (buffer == null || buffer.capacity() < packet.data.length) throw new IllegalStateException("video buffer");
            buffer.clear();
            buffer.put(packet.data);
            long time = packet.frame.index*FRAME_MICROS;
            codec.queueInputBuffer(slot,0,packet.data.length,time,0);
            submitted.put(time,packet.frame);
            while (submitted.size() > 40) submitted.pollFirstEntry();
            pending.removeFirst();
        }
    }

    Frame showLatest() {
        if (codec == null) return null;
        int newest = -1;
        Frame result = null;
        for (int i=0; i<8; i++) {
            int index = codec.dequeueOutputBuffer(info,0);
            if (index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) continue;
            if (index < 0) break;
            Frame frame = submitted.remove(info.presentationTimeUs);
            if ((info.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0 || frame == null) {
                codec.releaseOutputBuffer(index,false);
                continue;
            }
            if (newest >= 0) codec.releaseOutputBuffer(newest,false);
            newest = index;
            result = frame;
        }
        if (newest >= 0) codec.releaseOutputBuffer(newest,true);
        submit(System.nanoTime());
        return result;
    }

    private void recover() { pending.clear(); needsKeyframe = true; }
    void close() {
        pending.clear();
        submitted.clear();
        previous = 0;
        needsKeyframe = false;
        if (codec != null) {
            try { codec.release(); } catch (RuntimeException ignored) {}
            codec = null;
        }
    }
}
