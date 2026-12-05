import Foundation

@MainActor
final class Transport {
    private var socket: URLSessionWebSocketTask?
    private var reader: Task<Void, Never>?
    private var writer: Task<Void, Never>?
    private var queue: [URLSessionWebSocketTask.Message] = []
    private(set) var busy = false
    var running: Bool { socket != nil }
    var onRead: ((URLSessionWebSocketTask.Message) -> Void)?
    var onStop: (() -> Void)?
    var onDrain: (() -> Void)?

    func start(_ request: URLRequest, session: URLSession = .shared) {
        stop()
        let task = session.webSocketTask(with: request)
        task.maximumMessageSize = 1_048_576
        socket = task
        task.resume()
        reader = Task { [weak self] in
            do {
                while !Task.isCancelled {
                    let message = try await task.receive()
                    guard let self, self.socket == task else { return }
                    self.onRead?(message)
                }
            } catch {
                guard let self, self.socket == task else { return }
                self.stop()
                self.onStop?()
            }
        }
    }

    func put(_ message: URLSessionWebSocketTask.Message) {
        guard let socket else { return }
        guard queue.count < 96 else { stop(); onStop?(); return }
        queue.append(message)
        guard writer == nil else { return }
        busy = true
        writer = Task { [weak self] in
            guard let self else { return }
            do {
                while self.socket == socket, !self.queue.isEmpty {
                    let message = self.queue.removeFirst()
                    try await socket.send(message)
                }
                guard self.socket == socket else { return }
                self.writer = nil
                self.busy = false
                self.onDrain?()
            } catch {
                guard self.socket == socket else { return }
                self.stop()
                self.onStop?()
            }
        }
    }

    func stop() {
        let current = socket
        socket = nil
        reader?.cancel()
        writer?.cancel()
        reader = nil
        writer = nil
        queue.removeAll()
        busy = false
        current?.cancel(with: .goingAway, reason: nil)
    }
}
