// SteamGPTK fork modifications, 2026-10-15. Existing component licenses apply.
// Prefix rebuild feature, experimental, blah blah.

import Darwin
import Foundation

extension PrefixTools {
    @discardableResult
    static func recreate(
        _ prefix: WinePrefix,
        runner: URL = SupportPaths.currentRunner,
        now: Date = .now,
        keepBackup: Bool = true
    ) throws -> URL? {
        guard let claim = PrefixStore.claim(prefix) else {
            throw StepFailure(
                step: "Recreate prefix",
                detail: "\(prefix.title) is running. Quit the game first."
            )
        }

        defer { claim.release() }

        if let held = PrefixStore.backups(of: prefix).last,
            !FileManager.default.fileExists(
                atPath: prefix.pfx.appending(path: "user.reg").path(percentEncoded: false))
        {
            throw StepFailure(
                step: "Recreate prefix",
                detail: "\(held.path(percentEncoded: false)) is left from a rebuild that did not "
                    + "finish and may hold the only copy of the saves. Move it somewhere safe, "
                    + "then try again."
            )
        }

        let loader = loader(runner: runner)
        guard FileManager.default.isExecutableFile(atPath: loader.path(percentEncoded: false)) else {
            throw StepFailure(
                step: "Recreate prefix",
                detail: "No compatibility tool at \(loader.path(percentEncoded: false)). "
                    + "Use Set Up Compatibility Tool first."
            )
        }

        let fm = FileManager.default
        let fresh = prefix.root.appending(path: "pfx.rebuild")
        if fm.fileExists(atPath: fresh.path(percentEncoded: false)) {
            try fm.removeItem(at: fresh)
        }
        defer { try? fm.removeItem(at: fresh) }
        try fm.createDirectory(at: fresh, withIntermediateDirectories: true)

        var environment = environment(prefix: prefix, runner: runner)
        environment["WINEPREFIX"] = fresh.path(percentEncoded: false)
        layOutProfile(in: fresh)
        _ = try Shell.check(loader.path(percentEncoded: false), ["wineboot", "--init"], environment: environment)

        let carry = Carry(from: prefix.pfx, to: fresh)
        if prefix.isShortcut { try carry.validateRoots() }
        carry.userData()
        carry.driveContents(keepPrograms: prefix.isShortcut)

        if let first = carry.lost.first {
            AppLog.note("rebuild \(prefix.appID) refused, did not carry: \(carry.lost.joined(separator: ", "))")
            throw StepFailure(
                step: "Recreate prefix",
                detail: "\(first) could not be copied out of the prefix. The prefix has been "
                    + "left as it was and nothing has been lost. Check free space and "
                    + "permissions, then try again."
            )
        }
        if prefix.isShortcut { try carry.machineSoftware() }

        let parked = fm.fileExists(atPath: prefix.pfx.path(percentEncoded: false))
        let previous = backupSlot(in: prefix.root, at: now)
        if parked {
            try fm.moveItem(at: prefix.pfx, to: previous)
        }
        do {
            try fm.moveItem(at: fresh, to: prefix.pfx)
        } catch {
            if parked { try? fm.moveItem(at: previous, to: prefix.pfx) }
            throw error
        }
        guard parked else { return nil }
        guard keepBackup else {
            try? fm.removeItem(at: previous)
            return nil
        }
        return previous
    }

    @discardableResult
    static func backUp(_ prefix: WinePrefix, now: Date = .now) throws -> URL {
        guard let claim = PrefixStore.claim(prefix) else {
            throw StepFailure(
                step: "Back up prefix",
                detail: "\(prefix.title) is running. Quit the game first."
            )
        }

        defer { claim.release() }
        let fm = FileManager.default
        guard fm.fileExists(atPath: prefix.pfx.path(percentEncoded: false)) else {
            throw StepFailure(
                step: "Back up prefix",
                detail: "\(prefix.title) does not appear to have a prefix to back up."
            )
        }

        let slot = backupSlot(in: prefix.root, at: now)
        do {
            try fm.copyItem(at: prefix.pfx, to: slot)
        } catch {
            try? fm.removeItem(at: slot)
            throw error
        }
        return slot
    }

    private static func backupSlot(in root: URL, at now: Date) -> URL {
        let stamp = PrefixStore.backupClock().string(from: now)

        let fm = FileManager.default
        var slot = root.appending(path: "\(PrefixStore.backupPrefix)-\(stamp)")
        var next = 2
        while fm.fileExists(atPath: slot.path(percentEncoded: false)) {
            slot = root.appending(path: "\(PrefixStore.backupPrefix)-\(stamp)-\(next)")
            next += 1
        }
        return slot
    }

    private static func layOutProfile(in fresh: URL) {
        let fm = FileManager.default
        let users = fresh.appending(path: "drive_c/users")
        let profile = users.appending(path: "steamuser")
        try? fm.createDirectory(at: profile, withIntermediateDirectories: true)

        for folder in [
            "Documents", "Desktop", "Downloads", "Music", "Pictures", "Videos", "Templates",
            "AppData/Local", "AppData/Roaming",
        ] {
            try? fm.createDirectory(
                at: profile.appending(path: folder), withIntermediateDirectories: true)
        }

        for (legacy, target) in [
            ("Local Settings/Application Data", "../AppData/Local"),
            ("Application Data", "./AppData/Roaming"),
            ("My Documents", "./Documents"),
        ] {
            let link = profile.appending(path: legacy)
            try? fm.createDirectory(
                at: link.deletingLastPathComponent(), withIntermediateDirectories: true)
            try? fm.createSymbolicLink(
                atPath: link.path(percentEncoded: false), withDestinationPath: target)
        }
        try? fm.createSymbolicLink(
            atPath: users.appending(path: "crossover").path(percentEncoded: false),
            withDestinationPath: "steamuser")
        let account = NSUserName()
        if account != "steamuser", account != "crossover", !account.contains("/"), !account.isEmpty {
            try? fm.createSymbolicLink(atPath: users.appending(path: account).path,
                                      withDestinationPath: "steamuser")
        }
    }
}

private final class Carry {
    private let old: URL
    private let fresh: URL
    private let fm = FileManager.default

    private(set) var lost: [String] = []

    private var carried: Set<String> = []

    private var pendingLinks: [(from: URL, to: URL)] = []

    init(from old: URL, to fresh: URL) {
        self.old = old
        self.fresh = fresh
    }

    func userData() {
        let source = old.appending(path: "drive_c/users")
        let destination = fresh.appending(path: "drive_c/users")

        let profiles = realEntries(in: source).filter(directoryExists)
        for profile in profiles {
            merge(profile, into: landing(forProfile: profile, under: destination))
        }
        for link in pendingLinks { carryLinks(from: link.from, to: link.to) }
        carryLinks(from: source, to: destination)

        let registry = old.appending(path: "user.reg")
        guard fm.fileExists(atPath: registry.path(percentEncoded: false)) else { return }
        let landing = fresh.appending(path: "user.reg")
        try? fm.removeItem(at: landing)
        attempt(registry) { try fm.copyItem(at: registry, to: landing) }
    }

    // Wine may create links inside the profile. The anchors we enumerate must be directories.
    func validateRoots() throws {
        for root in [old, fresh] {
            for folder in [root, root.appending(path: "drive_c"), root.appending(path: "drive_c/users")] {
                do {
                    if try type(of: folder) == .typeDirectory { continue }
                    throw StepFailure(step: "Recreate prefix", detail: "Expected a directory at \(folder.path).")
                } catch let error as CocoaError where error.code == .fileReadNoSuchFile && root == old {
                    break
                }
            }
        }
    }

    private func type(of entry: URL) throws -> FileAttributeType? {
        try fm.attributesOfItem(atPath: entry.path(percentEncoded: false))[.type] as? FileAttributeType
    }

    func driveContents(keepPrograms: Bool) {
        let source = old.appending(path: "drive_c")
        let destination = fresh.appending(path: "drive_c")
        guard directoryExists(source) else { return }
        let programs: Set<String> = ["program files", "program files (x86)", "programdata"]
        do {
            try fill(destination, from: source, merging: keepPrograms ? programs : [])
        } catch {
            lost.append((error as NSError).userInfo[NSFilePathErrorKey] as? String ?? source.path)
        }
    }

    // Copy absent entries, including links themselves. Recurse only where both sides really
    // are directories. A file supplied by wineboot wins a file/file collision.
    private func fill(_ destination: URL, from source: URL, merging allowed: Set<String>? = nil) throws {
        let template = try fm.contentsOfDirectory(at: destination, includingPropertiesForKeys: nil)
        let byName = Dictionary(grouping: template) { $0.lastPathComponent.lowercased() }
        var merged: Set<String> = []
        for entry in try fm.contentsOfDirectory(at: source, includingPropertiesForKeys: nil) {
            let name = entry.lastPathComponent.lowercased()
            guard let matches = byName[name] else {
                try fm.copyItem(at: entry, to: destination.appending(path: entry.lastPathComponent))
                continue
            }
            if let allowed, !allowed.contains(name) { continue }
            guard matches.count == 1, let landing = matches.first, merged.insert(name).inserted else {
                throw CocoaError(.fileWriteFileExists, userInfo: [NSFilePathErrorKey: entry.path])
            }
            switch (try type(of: entry), try type(of: landing)) {
            case (.typeDirectory, .typeDirectory):
                try fill(landing, from: entry)
            case (.typeRegular, .typeRegular):
                continue
            case (.typeSymbolicLink, .typeSymbolicLink)
                where try fm.destinationOfSymbolicLink(atPath: entry.path)
                    == fm.destinationOfSymbolicLink(atPath: landing.path):
                continue
            default:
                throw CocoaError(.fileWriteFileExists, userInfo: [NSFilePathErrorKey: entry.path])
            }
        }
    }

    func machineSoftware() throws {
        let source = old.appending(path: "system.reg")
        let landing = fresh.appending(path: "system.reg")
        let previous: Data
        do {
            previous = try readRegistry(source)
        } catch let error as CocoaError where error.code == .fileReadNoSuchFile {
            return
        }
        let template = try readRegistry(landing)
        var vendors: Set<String> = []
        Self.softwareSections(in: template) { vendor, _ in vendors.insert(vendor) }
        var merged = template
        Self.softwareSections(in: previous) { vendor, section in
            guard !vendors.contains(vendor) else { return }
            if merged.last != 0x0a { merged.append(0x0a) }
            merged.append(0x0a)
            merged.append(section)
        }
        if merged.count != template.count {
            if merged.last != 0x0a { merged.append(0x0a) }
            try checkRegistrySize(Int64(merged.count), at: landing)
            try merged.write(to: landing, options: .atomic)
        }
    }

    private func readRegistry(_ file: URL) throws -> Data {
        let fd = open(file.path(percentEncoded: false), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)
        guard fd >= 0 else {
            if errno == ENOENT { throw CocoaError(.fileReadNoSuchFile) }
            throw StepFailure(step: "Recreate prefix", detail: "Cannot read the registry file at \(file.path).")
        }
        let handle = FileHandle(fileDescriptor: fd, closeOnDealloc: true)
        var info = stat()
        guard fstat(fd, &info) == 0, info.st_mode & S_IFMT == S_IFREG else {
            throw StepFailure(step: "Recreate prefix", detail: "Expected a regular registry file at \(file.path).")
        }
        try checkRegistrySize(info.st_size, at: file)
        let data = try handle.read(upToCount: Int(info.st_size) + 1) ?? Data()
        guard data.count == info.st_size else {
            throw StepFailure(step: "Recreate prefix", detail: "The registry changed while reading \(file.path).")
        }
        return data
    }

    // Bound both the inputs and the result so a successful rebuild can be repeated.
    private func checkRegistrySize(_ size: Int64, at file: URL) throws {
        guard size <= 128 * 1024 * 1024 else {
            throw StepFailure(step: "Recreate prefix", detail: "Registry file exceeds 128 MiB at \(file.path).")
        }
    }

    // Only decode the section names. Values, timestamps, multiline data and original line
    // endings pass through as bytes. Each registry view has its own set of installed vendors.
    private static func softwareSections(in data: Data, visit: (String, Data) -> Void) {
        var vendor: String?
        var sectionStart = data.startIndex
        var line = data.startIndex
        while line < data.endIndex {
            let end = data[line...].firstIndex(of: 0x0a) ?? data.endIndex
            if data[line] == 0x5b {
                if let vendor { visit(vendor, data[sectionStart..<line]) }
                sectionStart = line
                vendor = nil
                if let close = data[line..<end].lastIndex(of: 0x5d) {
                    vendor = registryVendor(in: data[(line + 1)..<close])
                }
            }
            line = end < data.endIndex ? end + 1 : end
        }
        if let vendor { visit(vendor, data[sectionStart...]) }
    }

    private static func registryVendor(in key: Data) -> String? {
        guard let name = String(data: key, encoding: .utf8) ?? String(data: key, encoding: .isoLatin1)
        else { return nil }
        let parts = name.lowercased()
            .split(separator: "\\\\", maxSplits: 3, omittingEmptySubsequences: false)
        guard parts.count >= 2, parts[0] == "software", !parts[1].isEmpty else { return nil }
        guard parts[1] == "wow6432node" else { return String(parts[1]) }
        guard parts.count >= 3, !parts[2].isEmpty else { return nil }
        return parts[1...2].joined(separator: "\\")
    }

    private func attempt(_ source: URL, _ work: () throws -> Void) {
        do { try work() } catch { lost.append(source.path(percentEncoded: false)) }
    }

    private func landing(forProfile profile: URL, under users: URL) -> URL {
        let name = profile.lastPathComponent
        let shared = name == "crossover" || name == "steamuser"
        return users.appending(path: shared ? "steamuser" : name)
    }

    private func merge(_ source: URL, into landing: URL) {
        if isBrokenLink(landing) { try? fm.removeItem(at: landing) }
        guard !escapes(landing) else {
            park(source, beside: landing)
            return
        }
        var landingIsDirectory: ObjCBool = false
        let occupied = fm.fileExists(
            atPath: landing.path(percentEncoded: false), isDirectory: &landingIsDirectory)

        guard directoryExists(source) else {
            if occupied {
                guard !landingIsDirectory.boolValue else {
                    park(source, beside: landing)
                    return
                }
                guard carried.insert(identity(of: landing)).inserted else {
                    park(source, beside: landing)
                    return
                }
                try? fm.removeItem(at: landing)
            } else {
                carried.insert(identity(of: landing))
            }
            attempt(source) { try fm.copyItem(at: source, to: landing) }
            return
        }
        if !occupied {
            attempt(source) {
                try fm.createDirectory(at: landing, withIntermediateDirectories: true)
            }
            carried.insert(identity(of: landing))
        } else if !landingIsDirectory.boolValue {
            park(source, beside: landing)
            return
        } else if carried.contains(identity(of: landing)) {
            park(source, beside: landing)
            return
        }
        for entry in realEntries(in: source) {
            merge(entry, into: landing.appending(path: entry.lastPathComponent))
        }
        pendingLinks.append((from: source, to: landing))
    }

    private func park(_ source: URL, beside landing: URL) {
        let parent = landing.deletingLastPathComponent()
        var name = landing.lastPathComponent + " BACKUP"
        var next = 2
        while fm.fileExists(atPath: parent.appending(path: name).path(percentEncoded: false)) {
            name = landing.lastPathComponent + " BACKUP \(next)"
            next += 1
        }
        attempt(source) { try fm.copyItem(at: source, to: parent.appending(path: name)) }
    }

    private func identity(of landing: URL) -> String {
        landing.deletingLastPathComponent().resolvingSymlinksInPath()
            .appending(path: landing.lastPathComponent).path(percentEncoded: false)
    }

    private func isBrokenLink(_ url: URL) -> Bool {
        let values = try? url.resourceValues(forKeys: [.isSymbolicLinkKey])
        guard values?.isSymbolicLink == true else { return false }
        return !fm.fileExists(atPath: url.path(percentEncoded: false))
    }

    private func escapes(_ landing: URL) -> Bool {
        let values = try? landing.resourceValues(forKeys: [.isSymbolicLinkKey])
        guard values?.isSymbolicLink == true else { return false }
        let inside = fresh.resolvingSymlinksInPath().pathComponents
        return !landing.resolvingSymlinksInPath().pathComponents.starts(with: inside)
    }

    private func directoryExists(_ url: URL) -> Bool {
        var isDirectory: ObjCBool = false
        let found = fm.fileExists(
            atPath: url.path(percentEncoded: false), isDirectory: &isDirectory)
        return found && isDirectory.boolValue
    }

    private func realEntries(in url: URL) -> [URL] {
        guard directoryExists(url) else { return [] }
        var found: [URL] = []
        attempt(url) {
            found = try fm.contentsOfDirectory(
                at: url,
                includingPropertiesForKeys: [.isDirectoryKey, .isSymbolicLinkKey],
                options: []
            )
        }
        return found
            .filter { entry in
                (try? entry.resourceValues(forKeys: [.isSymbolicLinkKey]))?.isSymbolicLink != true
            }
            .sorted { $0.lastPathComponent < $1.lastPathComponent }
    }

    private func carryLinks(from old: URL, to fresh: URL) {
        guard directoryExists(old) else { return }
        var entries: [URL] = []
        attempt(old) {
            entries = try fm.contentsOfDirectory(
                at: old, includingPropertiesForKeys: [.isSymbolicLinkKey], options: [])
        }
        for entry in entries {
            let values = try? entry.resourceValues(forKeys: [.isSymbolicLinkKey])
            guard values?.isSymbolicLink == true else { continue }
            let landing = fresh.appending(path: entry.lastPathComponent)
            guard !fm.fileExists(atPath: landing.path(percentEncoded: false)) else { continue }
            guard let points = try? fm.destinationOfSymbolicLink(
                atPath: entry.path(percentEncoded: false)) else { continue }
            attempt(entry) {
                try fm.createSymbolicLink(atPath: landing.path(percentEncoded: false),
                                          withDestinationPath: points)
            }
        }
    }
}
