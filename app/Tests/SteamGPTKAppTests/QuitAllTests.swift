import Foundation
import Synchronization
import Testing

@testable import SteamGPTKApp

private func makeQuitScratch(_ name: String) throws -> URL {
    let dir = FileManager.default.temporaryDirectory
        .appending(path: "steamgptk-\(name)-\(UUID().uuidString)")
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    return dir
}

private func makeQuitPrefix(in dir: URL, appID: String = "220", title: String = "Half-Life 2") throws -> WinePrefix {
    let library = SteamLibrary(root: dir.appending(path: "steam"))
    let apps = library.steamapps
    try FileManager.default.createDirectory(at: apps, withIntermediateDirectories: true)
    let manifest = apps.appending(path: "appmanifest_\(appID).acf")
    try """
        "AppState"
        {
            "appid" "\(appID)"
            "name" "\(title)"
        }
        """
        .write(to: manifest, atomically: true, encoding: .utf8)
    let prefix = WinePrefix(appID: appID, name: title, library: library, lastUsed: nil)
    try FileManager.default.createDirectory(at: prefix.pfx, withIntermediateDirectories: true)
    return prefix
}

@Suite("Quit All Running Applications")
struct QuitAllTests {

    private func holder(of file: URL) throws -> Process {
        let process = Process()
        process.executableURL = URL(filePath: "/bin/sh")
        process.arguments = ["-c", #"exec 3< "$1"; exec /bin/sleep 60"#, "holder", file.path(percentEncoded: false)]
        try process.run()
        let deadline = Date.now.addingTimeInterval(5)
        while PrefixStore.serverProcesses(in: file.deletingLastPathComponent()).isEmpty, Date.now < deadline {
            Thread.sleep(forTimeInterval: 0.05)
        }
        return process
    }

    private func running(_ prefix: WinePrefix, root: URL) throws -> (URL, Process) {
        let server = try #require(PrefixStore.serverDirectory(of: prefix, root: root))
        try FileManager.default.createDirectory(at: server, withIntermediateDirectories: true)
        let socket = server.appending(path: "socket")
        try Data().write(to: socket)
        return (server, try holder(of: socket))
    }

    @Test("An idle prefix is left alone")
    func idle() throws {
        let dir = try makeQuitScratch("quit-idle")
        defer { try? FileManager.default.removeItem(at: dir) }
        let prefix = try makeQuitPrefix(in: dir)
        #expect(!PrefixTools.quit(prefix, runner: dir.appending(path: "none"), root: dir.appending(path: "sockets")))
    }

    @Test("Processes still holding the server folder are killed when there is no runner")
    func killsWithoutRunner() throws {
        let dir = try makeQuitScratch("quit-norunner")
        defer { try? FileManager.default.removeItem(at: dir) }
        let prefix = try makeQuitPrefix(in: dir)
        let root = dir.appending(path: "sockets")
        let (server, process) = try running(prefix, root: root)
        defer { if process.isRunning { process.terminate() } }

        #expect(PrefixTools.quit(prefix, runner: dir.appending(path: "none"), root: root, wait: 0.2))
        process.waitUntilExit()
        #expect(process.terminationReason == .uncaughtSignal && process.terminationStatus == SIGKILL)
        #expect(PrefixStore.serverProcesses(in: server).isEmpty)
    }

    @Test("The runner's wineserver is asked to stop first")
    func asksWineserver() throws {
        let dir = try makeQuitScratch("quit-runner")
        defer { try? FileManager.default.removeItem(at: dir) }
        let prefix = try makeQuitPrefix(in: dir)
        let root = dir.appending(path: "sockets")
        let (_, process) = try running(prefix, root: root)
        defer { if process.isRunning { process.terminate() } }

        let runner = dir.appending(path: "runner")
        let bin = runner.appending(path: "bin")
        try FileManager.default.createDirectory(at: bin, withIntermediateDirectories: true)
        let wine = bin.appending(path: "wine")
        try Data("#!/bin/sh\nexit 0\n".utf8).write(to: wine)
        try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: wine.path(percentEncoded: false))
        let server = bin.appending(path: "wineserver")
        let asked = dir.appending(path: "asked")
        try Data("#!/bin/sh\nprintf '%s %s' \"$1\" \"$WINEPREFIX\" > '\(asked.path(percentEncoded: false))'\nkill \(process.processIdentifier)\n".utf8)
            .write(to: server)
        try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: server.path(percentEncoded: false))

        #expect(PrefixTools.quit(prefix, runner: runner, root: root, wait: 5))
        process.waitUntilExit()
        #expect(process.terminationStatus == SIGTERM)
        #expect(try String(contentsOf: asked, encoding: .utf8) == "-k \(prefix.pfx.path(percentEncoded: false))")
    }
}

@Suite("Quit All Running Applications, finding what runs")
struct QuitAllFindingTests {

    @Test("A server folder Wine left behind does not count as running")
    func leftoverFolder() throws {
        let dir = try makeQuitScratch("quit-leftover")
        defer { try? FileManager.default.removeItem(at: dir) }
        let prefix = try makeQuitPrefix(in: dir)
        let root = dir.appending(path: "sockets")
        let server = try #require(PrefixStore.serverDirectory(of: prefix, root: root))
        try FileManager.default.createDirectory(at: server, withIntermediateDirectories: true)
        try Data().write(to: server.appending(path: "socket"))

        #expect(PrefixStore.running([prefix], root: root).isEmpty)

        let holder = Process()
        holder.executableURL = URL(filePath: "/bin/sh")
        holder.arguments = ["-c", #"exec 3< "$1"; exec /bin/sleep 60"#, "holder",
                            server.appending(path: "socket").path(percentEncoded: false)]
        try holder.run()
        defer { holder.terminate() }
        let deadline = Date.now.addingTimeInterval(5)
        while PrefixStore.serverProcesses(in: server).isEmpty, Date.now < deadline {
            Thread.sleep(forTimeInterval: 0.05)
        }
        #expect(PrefixStore.running([prefix], root: root).map(\.id) == [prefix.id])
    }

    @MainActor
    @Test("With nothing running the button reports it without asking or marking prefixes busy")
    func nothingRunning() async throws {
        let dir = try makeQuitScratch("quit-nothing")
        defer { try? FileManager.default.removeItem(at: dir) }
        let prefix = try makeQuitPrefix(in: dir)
        let model = PrefixesModel(libraries: { [prefix.library] }, findRunning: { _ in [] }, quitPrefix: { _ in false })
        await model.load()
        #expect(!model.prefixes.isEmpty)

        await model.requestQuitAll()
        #expect(model.pendingConfirmation == nil)
        #expect(!model.isBusy)
        #expect(model.outcome == "Nothing was running.")

        await model.requestQuitAll()
        #expect(model.pendingConfirmation == nil)
        #expect(model.outcome == "Nothing was running.")
    }

    @MainActor
    @Test("With something running the button asks first")
    func somethingRunning() async throws {
        let dir = try makeQuitScratch("quit-something")
        defer { try? FileManager.default.removeItem(at: dir) }
        let prefix = try makeQuitPrefix(in: dir)
        let model = PrefixesModel(libraries: { [prefix.library] }, findRunning: { $0 }, quitPrefix: { _ in true })
        await model.load()

        await model.requestQuitAll()
        guard case .quitAll = model.pendingConfirmation else {
            Issue.record("no confirmation was asked for")
            return
        }
        #expect(model.outcome == nil)
        #expect(!model.isBusy)
    }

    @MainActor
    @Test("Confirming looks again for what is running")
    func confirmLooksAgain() async throws {
        let dir = try makeQuitScratch("quit-again")
        defer { try? FileManager.default.removeItem(at: dir) }
        let prefix = try makeQuitPrefix(in: dir)
        let looks = Mutex(0)
        let model = PrefixesModel(libraries: { [prefix.library] }, findRunning: {
            looks.withLock { $0 += 1 }
            return $0
        }, quitPrefix: { _ in true })
        await model.load()

        await model.requestQuitAll()
        model.pendingConfirmation = nil
        await model.quitAll()
        #expect(looks.withLock { $0 } == 2)
        #expect(model.outcome == "Closed \(prefix.title).")
    }

    @MainActor
    @Test("Another question already on screen is not replaced")
    func keepsOtherQuestion() async throws {
        let dir = try makeQuitScratch("quit-other")
        defer { try? FileManager.default.removeItem(at: dir) }
        let prefix = try makeQuitPrefix(in: dir)
        let model = PrefixesModel(libraries: { [prefix.library] }, findRunning: { $0 }, quitPrefix: { _ in true })
        await model.load()

        model.pendingConfirmation = .delete([prefix])
        await model.requestQuitAll()
        #expect(model.pendingConfirmation == .delete([prefix]))
    }
}
