import CoreGraphics
import CoreImage
import CoreMedia
import CoreVideo
import Foundation
import ScreenCaptureKit
import VideoToolbox
import Vision

struct VideoRegion: Equatable {
    let x: Float
    let y: Float
    let width: Float
    let height: Float

    func differs(from old: VideoRegion) -> Bool {
        abs(x - old.x) > 0.002 || abs(y - old.y) > 0.002 ||
            abs(width - old.width) > 0.002 || abs(height - old.height) > 0.002
    }

    static func read(_ info: [SCStreamFrameInfo: Any], width: Int, height: Int) -> VideoRegion {
        let rectangle: CGRect?
        if let direct = info[.contentRect] as? CGRect { rectangle = direct }
        else if let dictionary = info[.contentRect] as? NSDictionary {
            rectangle = CGRect(dictionaryRepresentation: dictionary as CFDictionary)
        } else { rectangle = nil }
        let scale = info[.scaleFactor] as? CGFloat ?? 1
        guard let rectangle, rectangle.width > 0, rectangle.height > 0 else {
            return VideoRegion(x: 0, y: 0, width: 1, height: 1)
        }
        let x = max(0, min(1, rectangle.minX * scale / CGFloat(width)))
        let y = max(0, min(1, rectangle.minY * scale / CGFloat(height)))
        let w = min(1 - x, rectangle.width * scale / CGFloat(width))
        let h = min(1 - y, rectangle.height * scale / CGFloat(height))
        guard w > 0.05, h > 0.05 else { return VideoRegion(x: 0, y: 0, width: 1, height: 1) }
        return VideoRegion(x: Float(x), y: Float(y), width: Float(w), height: Float(h))
    }
}

struct Picture {
    let number: UInt64
    let width: Int
    let height: Int
    let region: VideoRegion
    let parameters: [Data]
    let video: Data

    var bytes: Data {
        var record = Data([1])
        func add<T: FixedWidthInteger>(_ value: T) {
            var bigEndian = value.bigEndian
            withUnsafeBytes(of: &bigEndian) { record.append(contentsOf: $0) }
        }
        add(number)
        add(UInt16(width))
        add(UInt16(height))
        [region.x, region.y, region.width, region.height].forEach { add($0.bitPattern) }
        record.append(UInt8(parameters.count))
        for parameter in parameters { add(UInt16(parameter.count)); record.append(parameter) }
        record.append(video)
        return record
    }
}

final class Capture: NSObject, SCStreamOutput, SCStreamDelegate, @unchecked Sendable {
    private let queue = DispatchQueue(label: "app.premote.capture", qos: .userInteractive)
    private let inspection = DispatchQueue(label: "app.premote.composer", qos: .userInitiated)
    private var stream: SCStream?
    @MainActor private var outputLandscape = false
    private var encoder: VTCompressionSession?
    private var previousImage: CVPixelBuffer?
    private var latest: (CMSampleBuffer, VideoRegion)?
    private var lastEncoded: ContinuousClock.Instant?
    private var motionUntil: ContinuousClock.Instant?
    private var lastChange: ContinuousClock.Instant?
    private var waiting = false
    private var changed = false
    private var key = true
    private var stopped = false
    private var timer: DispatchWorkItem?
    private var scheduled: ContinuousClock.Instant?
    private var number: UInt64 = 0
    private var interval = Duration.nanoseconds(33_333_334)
    private var bitRate = 450_000
    private var metadata: (Int, Int, VideoRegion)?
    private let output: (Picture) -> Void
    private let failed: () -> Void

    init(output: @escaping (Picture) -> Void, failed: @escaping () -> Void) {
        self.output = output
        self.failed = failed
    }

    @MainActor func start(window: SCWindow, frame: CGRect) async throws {
        outputLandscape = frame.width > frame.height
        let stream = SCStream(filter: SCContentFilter(desktopIndependentWindow: window),
                              configuration: Self.configuration(for: frame.size), delegate: self)
        try stream.addStreamOutput(self, type: .screen, sampleHandlerQueue: queue)
        self.stream = stream
        try await stream.startCapture()
    }

    @MainActor func updateOutputOrientation(for geometry: CGSize) async throws {
        let landscape = geometry.width > geometry.height
        guard let stream, outputLandscape != landscape else { return }
        outputLandscape = landscape
        do { try await stream.updateConfiguration(Self.configuration(for: geometry)) }
        catch {
            if self.stream === stream, outputLandscape == landscape { outputLandscape = !landscape }
            throw error
        }
    }

    private static func configuration(for geometry: CGSize) -> SCStreamConfiguration {
        let portrait = geometry.height >= geometry.width
        let scale = min(2, (portrait ? 480 : 854) / geometry.width, (portrait ? 854 : 480) / geometry.height)
        let config = SCStreamConfiguration()
        config.width = max(4, Int(geometry.width * scale) / 2 * 2)
        config.height = max(4, Int(geometry.height * scale) / 2 * 2)
        config.minimumFrameInterval = CMTime(value: 1, timescale: 60)
        config.queueDepth = 3
        config.showsCursor = false
        config.capturesAudio = false
        config.ignoreShadowsSingleWindow = true
        config.ignoreGlobalClipSingleWindow = true
        config.pixelFormat = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
        return config
    }

    @MainActor func stop() {
        if let stream {
            self.stream = nil
            try? stream.removeStreamOutput(self, type: .screen)
            Task { try? await stream.stopCapture() }
        }
        queue.async { [self] in
            stopped = true
            timer?.cancel()
            latest = nil
            previousImage = nil
            if let encoder { VTCompressionSessionInvalidate(encoder); self.encoder = nil }
        }
    }

    func stream(_ stream: SCStream, didStopWithError error: Error) { failed() }

    func stream(_ stream: SCStream, didOutputSampleBuffer sample: CMSampleBuffer, of type: SCStreamOutputType) {
        guard !stopped, type == .screen, sample.isValid,
              let frame = (CMSampleBufferGetSampleAttachmentsArray(sample, createIfNecessary: false) as? [[SCStreamFrameInfo: Any]])?.first,
              let status = frame[.status] as? Int, [SCFrameStatus.complete.rawValue, SCFrameStatus.started.rawValue].contains(status),
              let pixels = sample.imageBuffer else { return }
        let region = VideoRegion.read(frame, width: CVPixelBufferGetWidth(pixels), height: CVPixelBufferGetHeight(pixels))
        if let previousImage, latest?.1 == region, Self.samePixels(previousImage, pixels) { return }
        previousImage = pixels
        latest = (sample, region)
        changed = true
        let now = ContinuousClock.now
        if lastChange.map({ $0.duration(to: now) < .milliseconds(100) }) == true {
            motionUntil = now + .milliseconds(450)
        }
        lastChange = now
        next()
    }

    func ready() { queue.async { [self] in waiting = false; next() } }
    func interact() { queue.async { [self] in motionUntil = .now + .milliseconds(550); next() } }
    func keyframe() { queue.async { [self] in key = true; next() } }

    private final class Recognition: @unchecked Sendable {
        private let lock = NSLock()
        private var continuation: CheckedContinuation<Bool, Never>?

        init(_ continuation: CheckedContinuation<Bool, Never>) { self.continuation = continuation }

        func finish(_ detected: Bool) {
            lock.lock()
            let pending = continuation
            continuation = nil
            lock.unlock()
            pending?.resume(returning: detected)
        }
    }

    struct CaretFrame {
        let pixels: CVPixelBuffer
        let region: VideoRegion
    }

    func caretFrame() async -> CaretFrame? {
        await withCheckedContinuation { reply in
            queue.async { [self] in
                guard !stopped, let (sample, region) = latest, let pixels = sample.imageBuffer else {
                    reply.resume(returning: nil)
                    return
                }
                reply.resume(returning: CaretFrame(pixels: pixels, region: region))
            }
        }
    }

    func caretAppeared(since before: CaretFrame?, x: Double, y: Double) async -> Bool {
        guard (0.10...0.94).contains(x), (0.31...0.98).contains(y), var previous = before else { return false }
        for delay in [0, 115, 210] {
            if delay > 0 { try? await Task.sleep(for: .milliseconds(delay)) }
            guard !Task.isCancelled, let current = await caretFrame() else { return false }
            if Self.caretChanged(previous, current, x: x, y: y) { return true }
            previous = current
        }
        return false
    }

    private static func caretChanged(_ before: CaretFrame, _ after: CaretFrame, x: Double, y: Double) -> Bool {
        let width = CVPixelBufferGetWidth(before.pixels)
        let height = CVPixelBufferGetHeight(before.pixels)
        guard before.pixels !== after.pixels, before.region == after.region,
              width == CVPixelBufferGetWidth(after.pixels), height == CVPixelBufferGetHeight(after.pixels),
              CVPixelBufferLockBaseAddress(before.pixels, .readOnly) == kCVReturnSuccess else { return false }
        defer { CVPixelBufferUnlockBaseAddress(before.pixels, .readOnly) }
        guard CVPixelBufferLockBaseAddress(after.pixels, .readOnly) == kCVReturnSuccess else { return false }
        defer { CVPixelBufferUnlockBaseAddress(after.pixels, .readOnly) }
        guard let a = CVPixelBufferGetBaseAddressOfPlane(before.pixels, 0)?.assumingMemoryBound(to: UInt8.self),
              let b = CVPixelBufferGetBaseAddressOfPlane(after.pixels, 0)?.assumingMemoryBound(to: UInt8.self)
        else { return false }
        let strideA = CVPixelBufferGetBytesPerRowOfPlane(before.pixels, 0)
        let strideB = CVPixelBufferGetBytesPerRowOfPlane(after.pixels, 0)
        let region = before.region
        let contentWidth = Double(width) * Double(region.width)
        let contentHeight = Double(height) * Double(region.height)
        let contentLeft = Double(width) * Double(region.x)
        let touchX = contentLeft + contentWidth * x
        let touchY = Double(height) * Double(region.y) + contentHeight * y
        let left = max(0, Int(contentLeft + contentWidth * 0.07))
        let right = min(width - 1, Int(touchX + 14))
        let top = max(0, Int(touchY - 22))
        let bottom = min(height - 1, Int(touchY + 22))
        guard left < right, top < bottom else { return false }
        return narrowVerticalChange(columns: left...right, rows: top...bottom) { col, row in
            Int(b[row * strideB + col]) - Int(a[row * strideA + col])
        }
    }

    static func narrowVerticalChange(columns: ClosedRange<Int>, rows: ClosedRange<Int>,
                                     difference: (Int, Int) -> Int) -> Bool {
        var left = columns.upperBound
        var right = columns.lowerBound
        var longest = 0
        for x in columns {
            var run = 0
            var direction = 0
            for y in rows {
                let delta = difference(x, y)
                let sign = delta > 31 ? 1 : delta < -31 ? -1 : 0
                if sign != 0 {
                    left = min(left, x)
                    right = max(right, x)
                    if right - left >= 5 { return false }
                }
                run = sign == 0 ? 0 : sign == direction ? run + 1 : 1
                direction = sign
                longest = max(longest, run)
            }
        }
        return (7...30).contains(longest)
    }

    func tappedComposer(x: Double, y: Double) async -> Bool {
        guard (0.08...0.94).contains(x), (0.30...0.98).contains(y) else { return false }
        return await withCheckedContinuation { reply in
            let result = Recognition(reply)
            queue.asyncAfter(deadline: .now() + .milliseconds(300)) { result.finish(false) }
            queue.async { [self] in
                guard !stopped, let (sample, region) = latest, let pixels = sample.imageBuffer else {
                    result.finish(false)
                    return
                }
                let imageX = Double(region.x) + x * Double(region.width)
                let imageY = 1 - Double(region.y) - y * Double(region.height)
                let pixelsWide = Double(CVPixelBufferGetWidth(pixels))
                let pixelsHigh = Double(CVPixelBufferGetHeight(pixels))
                // Scan only the text-entry strip near this verified click. The
                // frame and recognized text stay in memory on the Mac.
                let startY = max(0, imageY - 0.055)
                let stopY = min(1, imageY + 0.075)
                let roi = CGRect(x: (Double(region.x) + 0.07 * Double(region.width)) * pixelsWide,
                                 y: startY * pixelsHigh, width: 0.87 * Double(region.width) * pixelsWide,
                                 height: (stopY - startY) * pixelsHigh).integral
                inspection.async {
                    let source = CIImage(cvPixelBuffer: pixels)
                    let bounded = roi.intersection(source.extent)
                    let key = bounded.width > 20 && bounded.height > 10
                        ? Self.markedComposer(source, crop: bounded, touch: CGPoint(x: imageX * pixelsWide, y: imageY * pixelsHigh))
                        : false
                    result.finish(key)
                }
            }
        }
    }

    private static func markedComposer(_ image: CIImage, crop: CGRect, touch: CGPoint) -> Bool {
        let context = CIContext()
        let scaled = image.cropped(to: crop).transformed(by: CGAffineTransform(scaleX: 2, y: 2))
        guard let patch = context.createCGImage(scaled, from: scaled.extent) else { return false }
        let request = VNRecognizeTextRequest()
        request.recognitionLevel = .accurate
        request.recognitionLanguages = ["zh-Hans", "en-US"]
        request.usesLanguageCorrection = false
        let approved = ["询问chatgpt", "詢問chatgpt", "随心输入", "隨心輸入", "askanything", "askchatgpt",
                        "askcodex", "messagecodex", "输入消息", "輸入訊息", "typemessage", "typeamessage",
                        "typeyourmessage", "向codex提问", "询问codex", "给codex发消息", "输入你的问题"]
        do { try VNImageRequestHandler(cgImage: patch).perform([request]) }
        catch { return false }
        return request.results?.contains { result in
            guard result.topCandidates(3).contains(where: {
                $0.confidence >= 0.4 && approved.contains($0.string.lowercased().filter { $0.isLetter || $0.isNumber })
            }) else { return false }
            let box = result.boundingBox
            let line = crop.minY + box.midY * crop.height
            let left = crop.minX + box.minX * crop.width
            return abs(touch.y - line) <= max(14, box.height * crop.height * 1.4) &&
                touch.x >= left - 17 && touch.x <= min(crop.maxX, left + crop.width * 0.86)
        } == true
    }

    func quality(_ level: Int) {
        queue.async { [self] in
            interval = level == 2 ? .nanoseconds(41_666_667) : .nanoseconds(33_333_334)
            bitRate = level == 0 ? 450_000 : 300_000
            if let encoder { VTSessionSetProperty(encoder, key: kVTCompressionPropertyKey_AverageBitRate, value: bitRate as CFNumber) }
        }
    }

    private func next() {
        guard !stopped, !waiting, (changed || key), let (sample, region) = latest, let pixels = sample.imageBuffer else { return }
        let now = ContinuousClock.now
        let delay = motionUntil.map({ $0 > now }) == true ? interval : .milliseconds(125)
        if let lastEncoded, now < lastEncoded + delay {
            let due = lastEncoded + delay
            if scheduled == due { return }
            timer?.cancel()
            scheduled = due
            let remaining = now.duration(to: due).components
            let task = DispatchWorkItem { [weak self] in self?.scheduled = nil; self?.next() }
            timer = task
            queue.asyncAfter(deadline: .now() + .nanoseconds(Int(remaining.seconds * 1_000_000_000 + remaining.attoseconds / 1_000_000_000)),
                             execute: task)
            return
        }
        let width = CVPixelBufferGetWidth(pixels)
        let height = CVPixelBufferGetHeight(pixels)
        if let (oldWidth, oldHeight, _) = metadata, oldWidth != width || oldHeight != height {
            if let encoder { VTCompressionSessionInvalidate(encoder) }
            encoder = nil
            key = true
        }
        if encoder == nil { makeEncoder(width: width, height: height) }
        guard let encoder else { failed(); return }
        metadata = (width, height, region)
        let force = key ? [kVTEncodeFrameOptionKey_ForceKeyFrame: true] as CFDictionary : nil
        key = false
        changed = false
        waiting = true
        lastEncoded = now
        let timestamp = CMTime(value: Int64(DispatchTime.now().uptimeNanoseconds), timescale: 1_000_000_000)
        let status = VTCompressionSessionEncodeFrame(encoder, imageBuffer: pixels, presentationTimeStamp: timestamp,
            duration: .invalid, frameProperties: force, sourceFrameRefcon: nil, infoFlagsOut: nil)
        if status != noErr { failed() }
    }

    private func makeEncoder(width: Int, height: Int) {
        let status = VTCompressionSessionCreate(allocator: nil, width: Int32(width), height: Int32(height),
            codecType: kCMVideoCodecType_H264, encoderSpecification: nil, imageBufferAttributes: nil,
            compressedDataAllocator: nil, outputCallback: { context, _, status, _, buffer in
                guard let context else { return }
                let capture = Unmanaged<Capture>.fromOpaque(context).takeUnretainedValue()
                capture.queue.async {
                    guard !capture.stopped else { return }
                    if status == noErr, let buffer { capture.encoded(buffer) }
                    else { capture.waiting = false; capture.key = true; capture.next() }
                }
            }, refcon: Unmanaged.passUnretained(self).toOpaque(), compressionSessionOut: &encoder)
        guard status == noErr, let encoder else { return }
        VTSessionSetProperty(encoder, key: kVTCompressionPropertyKey_RealTime, value: kCFBooleanTrue)
        VTSessionSetProperty(encoder, key: kVTCompressionPropertyKey_AllowFrameReordering, value: kCFBooleanFalse)
        VTSessionSetProperty(encoder, key: kVTCompressionPropertyKey_ProfileLevel, value: kVTProfileLevel_H264_Baseline_AutoLevel)
        VTSessionSetProperty(encoder, key: kVTCompressionPropertyKey_ExpectedFrameRate, value: 30 as CFNumber)
        VTSessionSetProperty(encoder, key: kVTCompressionPropertyKey_AverageBitRate, value: bitRate as CFNumber)
        VTSessionSetProperty(encoder, key: kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, value: 3 as CFNumber)
        VTCompressionSessionPrepareToEncodeFrames(encoder)
    }

    private func encoded(_ sample: CMSampleBuffer) {
        guard let (width, height, region) = metadata, let block = sample.dataBuffer else {
            waiting = false
            key = true
            return
        }
        let info = (CMSampleBufferGetSampleAttachmentsArray(sample, createIfNecessary: false) as? [[CFString: Any]])?.first
        var parameters: [Data] = []
        if info?[kCMSampleAttachmentKey_NotSync] as? Bool != true, let description = sample.formatDescription {
            for index in 0..<2 {
                var pointer: UnsafePointer<UInt8>?
                var size = 0
                if CMVideoFormatDescriptionGetH264ParameterSetAtIndex(description, parameterSetIndex: index,
                    parameterSetPointerOut: &pointer, parameterSetSizeOut: &size, parameterSetCountOut: nil,
                    nalUnitHeaderLengthOut: nil) == noErr, let pointer, (1..<4096).contains(size) {
                    parameters.append(Data(bytes: pointer, count: size))
                }
            }
        }
        let size = CMBlockBufferGetDataLength(block)
        guard size > 0 && size < 950_000, parameters.isEmpty || parameters.count == 2 else { failed(); return }
        var bytes = Data(count: size)
        guard bytes.withUnsafeMutableBytes({
            CMBlockBufferCopyDataBytes(block, atOffset: 0, dataLength: size, destination: $0.baseAddress!)
        }) == kCMBlockBufferNoErr else { failed(); return }
        number += 1
        output(Picture(number: number, width: width, height: height, region: region, parameters: parameters, video: bytes))
    }

    private static func samePixels(_ a: CVPixelBuffer, _ b: CVPixelBuffer) -> Bool {
        guard CVPixelBufferGetWidth(a) == CVPixelBufferGetWidth(b), CVPixelBufferGetHeight(a) == CVPixelBufferGetHeight(b),
              CVPixelBufferGetPlaneCount(a) == 2, CVPixelBufferGetPlaneCount(b) == 2,
              CVPixelBufferLockBaseAddress(a, .readOnly) == kCVReturnSuccess else { return false }
        defer { CVPixelBufferUnlockBaseAddress(a, .readOnly) }
        guard CVPixelBufferLockBaseAddress(b, .readOnly) == kCVReturnSuccess else { return false }
        defer { CVPixelBufferUnlockBaseAddress(b, .readOnly) }
        for plane in 0..<2 {
            guard let p = CVPixelBufferGetBaseAddressOfPlane(a, plane), let q = CVPixelBufferGetBaseAddressOfPlane(b, plane) else { return false }
            let bytes = CVPixelBufferGetWidthOfPlane(a, plane) * (plane == 0 ? 1 : 2)
            let rows = CVPixelBufferGetHeightOfPlane(a, plane)
            let left = CVPixelBufferGetBytesPerRowOfPlane(a, plane)
            let right = CVPixelBufferGetBytesPerRowOfPlane(b, plane)
            for y in 0..<rows { if memcmp(p + y * left, q + y * right, bytes) != 0 { return false } }
        }
        return true
    }
}
